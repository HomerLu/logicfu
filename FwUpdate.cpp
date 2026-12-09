/*++
    MIT License
    
    Copyright (C) Microsoft Corporation. All rights reserved.

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE


Module Name:

    FwUpdate.cpp

Abstract:
    
    This module implements the Component Firmware Update (CFU) 
    protocol for updating a device's firmware image.

Environment:

    User mode.

--*/

#include <string>
#include <iostream>
#include <sstream>
#include <iterator>
#include "tchar.h"
#include <windows.h>
#include <winternl.h>
#include <vector>
#include "HidCommands.h"
#include "FwUpdate.h"
#include "SrecParser.h"
#include "HidUpdateCfu.h"
#include "Logger.h"

// Reads the 4 hex digits that follow Tag (e.g. L"PID_") in a HID device path.
static BOOL
GetIdFromDevicePath(
    _In_z_ PCWSTR DevicePath,
    _In_z_ PCWSTR Tag,
    _Out_ UINT16& Id)
{
    Id = 0;
    const size_t tagLength = wcslen(Tag);

    for (PCWSTR p = DevicePath; *p != L'\0'; p++)
    {
        if (_wcsnicmp(p, Tag, tagLength) != 0)
        {
            continue;
        }

        wchar_t digits[5] = { 0 };
        wcsncpy_s(digits, _countof(digits), p + tagLength, 4);

        wchar_t* end = nullptr;
        const unsigned long value = wcstoul(digits, &end, 16);
        if (end != digits + 4)
        {
            return FALSE;
        }

        Id = static_cast<UINT16>(value);
        return TRUE;
    }

    return FALSE;
}

_Check_return_
HRESULT
FwUpdateCfu::RetrieveDevicesWithVersions(_Out_ std::vector<PathAndVersion>& VectorInterfaces,
                                         _In_ CfuHidDeviceConfiguration& ProtocolSettings)
/*++

Routine Description:

    Attempts to retrieve the device path and version given a specified 
    configuration.

Arguments:
    
    VectorInterfaces -- The list of devices if found.
    
    ProtocolSettings -- The Vendor ID (VID), Product ID (PID), HID usage page
                        and Top Level Collection (TLC) of the device.

Return Value:

  S_OK on success or underlying failure code.

--*/
{
    HRESULT hr = S_OK;
    GUID deviceInterface;
    CONFIGRET cr;
    PWCHAR pInterfaceList = NULL;
    PWCHAR pInterface = NULL;
    VectorInterfaces.clear();
    VersionReport version = { 0 };
    std::wstring serialNumber;

    // Get list of installed HID devices.
    HidD_GetHidGuid(&deviceInterface);
    ULONG numCharacters = 0;
    cr = CM_Get_Device_Interface_List_SizeW(
        &numCharacters,
        &deviceInterface,
        NULL,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (cr != CR_SUCCESS)
    {
        hr = HRESULT_FROM_WIN32(cr);
        goto Exit;
    }

    // Get a list of the device interfaces.
    pInterfaceList = new (std::nothrow) WCHAR[numCharacters];
    if (!pInterfaceList)
    {
        hr = E_OUTOFMEMORY;
        goto Exit;
    }

    cr = CM_Get_Device_Interface_ListW(
        &deviceInterface,
        NULL,
        pInterfaceList,
        numCharacters,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);

    if (cr != CR_SUCCESS)
    {
        hr = HRESULT_FROM_WIN32(cr);
        goto Exit;
    }

    // Walk and filter the device interface list based on who responds to a 
    // version query.
    pInterface = pInterfaceList;
    while (*pInterface != L'\0')
    {
        hr = GetVersion(pInterface, version, serialNumber, ProtocolSettings);
        if (SUCCEEDED(hr))
        {
            PathAndVersion foundDeviceWithVersion = { std::wstring(pInterface), version, serialNumber };

            logger.Info("device_found", {
                {"Device", VectorInterfaces.size()},
                {"Header", Hex(version.header, 8)},
                {"LogiVersion", VerString(version.version.Major, version.version.Variant, version.version.Minor)},
                {"Property", Hex(version.property, 8)},
                {"SerialNumber", serialNumber.c_str()},
                {"DevicePath", pInterface}
            });

            VectorInterfaces.push_back(foundDeviceWithVersion);
        }

        pInterface += (wcslen(pInterface) + 1);
    }

    if (VectorInterfaces.size() != 0)
    {
        hr = S_OK;
    }

Exit:
    SAFE_DELETEA(pInterfaceList);
    return hr;
}

_Check_return_
HRESULT
FwUpdateCfu::GetVersion(_In_z_ PCWSTR DevicePath,
                        _Out_  VersionReport& VerReport,
                        _Out_  std::wstring& SerialNumber,
                        _In_   CfuHidDeviceConfiguration& ProtocolSettings)
/*++

Routine Description:

    Given a path and configuration, get the version.

Arguments:
    
    DevicePath       -- Path to the device.
    VerReport        -- The list of devices if found.
    SerialNumber     -- Serial number of the device; empty if it does not report one.
    ProtocolSettings -- The Vendor ID (VID), Product ID (PID), HID usage page
                        and Top Level Collection (TLC) of the device.

Return Value:

  S_OK on success or underlying failure code.

--*/

{
    HID_DEVICE device;
    NTSTATUS   status;
    HRESULT    hr = S_OK;
    device.hDevice = INVALID_HANDLE_VALUE;
    
    UINT16 id = 0;
    memset(&VerReport, 0, sizeof(VerReport));
    SerialNumber.clear();

    // A VID or PID that is set must match; one that is 0 matches any device.
    if (ProtocolSettings.Vid != 0 &&
        (!GetIdFromDevicePath(DevicePath, L"VID_", id) || id != ProtocolSettings.Vid))
    {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        goto Exit;
    }

    if (ProtocolSettings.Pid != 0 &&
        (!GetIdFromDevicePath(DevicePath, L"PID_", id) || id != ProtocolSettings.Pid))
    {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        goto Exit;
    }

    // Open a handle to the device.
    device.hDevice = CreateFileW(
        DevicePath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL);
    if (device.hDevice == INVALID_HANDLE_VALUE)
    {
        // Silent: with no VID/PID filter this is hit by every HID device that cannot be opened (e.g. keyboards).
        hr = HRESULT_FROM_WIN32(GetLastError());
        goto Exit;
    }

    // Try to get the device's preparsed HID data.
    if (!HidD_GetPreparsedData(device.hDevice, &device.PreparsedData))
    {
        hr = HRESULT_FROM_WIN32(GetLastError());
        goto Exit;
    }

    // Get device capabilities.
    status = HidP_GetCaps(device.PreparsedData, &device.Caps);
    if (!NT_SUCCESS(status))
    {
        logger.Error("get_caps_failed", {
            {"status", status},
            {"path", DevicePath}
        });
        hr = HRESULT_FROM_WIN32(status);
        goto Exit;
    }

    // Filter out hits for UsagePage
    if (device.Caps.UsagePage != ProtocolSettings.UsagePage)
    {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        goto Exit;
    }

    // Filter out hits for Usage Top Level Collection if set and not matched
    if (ProtocolSettings.UsageTlc != 0 && device.Caps.Usage != ProtocolSettings.UsageTlc)
    {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        goto Exit;
    }

    wchar_t serialNumber[MAX_SERIAL_NUMBER_LENGTH + 1] = { 0 };
    if (HidD_GetSerialNumberString(device.hDevice, serialNumber, sizeof(serialNumber)))
    {
        SerialNumber = serialNumber;
    }

    // Filter on the serial number if set; a device whose serial number cannot be read does not match
    if (ProtocolSettings.SerialNumber[0] != L'\0' && SerialNumber != ProtocolSettings.SerialNumber)
    {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        goto Exit;
    }

    if (!HidCommands::PopulateReportId(device, ProtocolSettings.Reports[FwUpdateVersion]))
    {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        goto Exit;
    }

    // Query device for "FeatureVersion" usage. 
    // If supported, get the version and return success.

    char reportBuffer[1024] = { 0 };
    UINT32 reportLengthRead = 0U;

    if (HidCommands::GetFeatureReport(device, ProtocolSettings.UsagePage, 
                                      ProtocolSettings.Reports[FwUpdateVersion].Usage, 
                                      reportBuffer, 
                                      sizeof(reportBuffer), 
                                      reportLengthRead))
    {
        if (reportLengthRead < sizeof(VersionReport))
        {
            // Invalid reportLength read
            logger.Error("invalid_version_report_length", {
                {"expected", sizeof(VersionReport)},
                {"actual", reportLengthRead}
            });
            hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            goto Exit;
        }

        //copy to output
        VerReport = *reinterpret_cast<VersionReport*>(reportBuffer); //copy to output
    }

Exit:
    if (device.hDevice != INVALID_HANDLE_VALUE)
    {
        CloseHandle(device.hDevice);
    }
    return hr;
}

_Check_return_
BOOL 
FwUpdateCfu::FwUpdateOfferSrec(
    _In_   CfuHidDeviceConfiguration& ProtocolSettings,
    _In_z_ const TCHAR* SrecBinPath,
    _In_z_ PCWSTR DevicePath,
    _In_   UINT8 ForceIgnoreVersion, 
    _In_   UINT8 ForceReset,
    _In_   UINT8 MajorNumber,
    _In_   UINT8 MinorNumber,
    _In_   UINT16 BuildNumber,
    _In_   const ProgressCallback& Progress)
/*++

Routine Description:

    Attempts to offer a firmware image to the device, and then
    if the offer is accepted deliver the payload. The offer carries component
    ID 1, protocol revision 2, the platform ID (the PID of the device) and
    the given version; every other field is 0.

Arguments:
    
    ProtocolSettings   -- Protocol settings.
    SrecBinPath        -- Path to the firmware image.
    DevicePath         -- Path to the device to open.
    ForceIgnoreVersion -- Instructs the FW to bypass version checking if allowed/applicable.
    ForceReset         -- Reset the device after fwupdate is complete if supported.
    MajorNumber        -- Offered version Major.
    MinorNumber        -- Offered version Variant.
    BuildNumber        -- Offered version Minor.
    Progress           -- Optional. Called before the first content packet and after each
                          acknowledgment with the bytes sent so far and the total payload bytes.

Return Value:

  S_OK on success or underlying failure code.

--*/
{

    HidCommands::READ_THREAD_CONTEXT  readContext;
    HANDLE     ReadThread = 0;
    HID_DEVICE deviceRead;
    HID_DEVICE deviceWrite;
    BOOL ret = FALSE;
    std::ifstream filePathStream;
    OfferDataUnion offerDataUnion = { 0 };
    VersionFormat offerVersion = { 0 };
    ContentData contentdata = { 0 };
    HidReportIdInfo report = { 0 };
    UINT16 platformId = 0;

    readEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!readEvent)
    {
        logger.Error("create_event_failed");
        goto Exit;
    }


    deviceRead.hDevice  = INVALID_HANDLE_VALUE;
    deviceWrite.hDevice = INVALID_HANDLE_VALUE;

    deviceRead.hDevice = CreateFileW(
        DevicePath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL);

    if (deviceRead.hDevice == INVALID_HANDLE_VALUE)
    {
        logger.Error("open_device_failed", {
            {"handle", std::string("read")},
            {"path", DevicePath}
        });
        goto Exit;
    }

    // Query the device for correct report ids for the configured usages provided in the settings file
    if (!HidCommands::PopulateReportId(deviceRead, ProtocolSettings.Reports[FWUpdateContent]) ||
        !HidCommands::PopulateReportId(deviceRead, ProtocolSettings.Reports[FWUpdateContentResponse]) ||
        !HidCommands::PopulateReportId(deviceRead, ProtocolSettings.Reports[FWUpdateOffer]) ||
        !HidCommands::PopulateReportId(deviceRead, ProtocolSettings.Reports[FWUpdateOfferResponse])
        )
    {
        logger.Error("usage_not_found", {
            {"path", DevicePath}
        });
        goto Exit;
    }

    deviceWrite.hDevice = CreateFileW(
        DevicePath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL);

    if (deviceWrite.hDevice == INVALID_HANDLE_VALUE)
    {
        logger.Error("open_device_failed", {
            {"handle", std::string("write")},
            {"path", DevicePath}
        });
        goto Exit;
    }

    readContext.readEvent = readEvent;
    readContext.HidDevice = &deviceRead;
    readContext.TerminateThread = FALSE;
    readContext.NumberOfReads = INFINITE_READS;

    ReadThread = CreateThread(
        NULL,
        0,
        (LPTHREAD_START_ROUTINE)HidCommands::AsynchReadThreadProc,
        (LPVOID)&readContext,
        0,
        (LPDWORD)&mThreadID);

    if (!ReadThread)
    {
        logger.Error("create_thread_failed");
        goto Exit;
    }

    char reportBuffer[REPORT_LENGTH_STANDARD] = { 0 };

    // Attempt to open the firmware srec file
    filePathStream.open(SrecBinPath, std::ios::binary);
    if (!filePathStream)
    {
        logger.Error("open_firmware_file_failed", {
            {"path", SrecBinPath}
        });
        goto Exit;
    }
    
    report = ProtocolSettings.Reports[FWUpdateOffer];
    UINT32 reportLength = report.size + 1;

    offerVersion.Major = MajorNumber;
    offerVersion.Minor = BuildNumber;
    offerVersion.Variant = MinorNumber;

    offerDataUnion.offerData.id = report.id;
    offerDataUnion.offerData.componentInfo.componentId = ProtocolSettings.OfferComponentId;
    offerDataUnion.offerData.componentInfo.forceReset = ForceReset;
    offerDataUnion.offerData.componentInfo.forceIgnoreVersion = ForceIgnoreVersion;
    offerDataUnion.offerData.componentInfo.token = ProtocolSettings.OfferToken;
    offerDataUnion.offerData.compatVariantMask = ProtocolSettings.OfferCompatVariantMask;
    static_assert(sizeof(offerVersion) == sizeof(offerDataUnion.offerData.version), "VersionFormat must be 32 bits");
    memcpy(&offerDataUnion.offerData.version, &offerVersion, sizeof(offerVersion));
    offerDataUnion.offerData.productInfo.protocolRevision = 2;
    if (ProtocolSettings.OfferPlatformId.has_value())
    {
        platformId = *ProtocolSettings.OfferPlatformId;
    }
    // When no platform ID is configured, prefer the selected device's PID.
    else if (!GetIdFromDevicePath(DevicePath, L"PID_", platformId))
    {
        platformId = ProtocolSettings.Pid;
    }
    offerDataUnion.offerData.productInfo.platformId = platformId;
    memcpy(reportBuffer, &offerDataUnion, sizeof(offerDataUnion));

    if (HidCommands::SetOutputReport(deviceWrite, reportBuffer, reportLength))
    {
        logger.Info("offer_sent", {
            {"bank", +offerDataUnion.offerData.productInfo.bank},
            {"milestone", +offerDataUnion.offerData.productInfo.milestone},
            {"platformId", Hex(offerDataUnion.offerData.productInfo.platformId)},
            {"protocolRevision", Hex(offerDataUnion.offerData.productInfo.protocolRevision)},
            {"compatVariantMask", Hex(offerDataUnion.offerData.compatVariantMask)},
            {"componentId", Hex(offerDataUnion.offerData.componentInfo.componentId)},
            {"forceIgnoreVersion", +offerDataUnion.offerData.componentInfo.forceIgnoreVersion},
            {"forceReset", +offerDataUnion.offerData.componentInfo.forceReset},
            {"segment", Hex(offerDataUnion.offerData.componentInfo.segment)},
            {"token", Hex(offerDataUnion.offerData.componentInfo.token)},
            {"version", Hex(offerDataUnion.offerData.version, 8)}
        });
    }
    else
    {
        DWORD lastError = GetLastError();
        logger.Error("offer_send_failed", {
            {"code", Hex(lastError, 8)},
            {"report", HexBytes(reportBuffer, reportLength)}
        });
    }

    report = ProtocolSettings.Reports[FWUpdateOfferResponse];
    reportBuffer[0] = report.id;
    reportLength = report.size + 1;

    UINT32 waitStatus = WaitForSingleObject(readEvent, READ_THREAD_TIMEOUT_MS);

    // If completionEvent was signaled, then a read just completed
    // so let's get the status and leave this loop and process the data

    if (WAIT_OBJECT_0 == waitStatus)
    {
        // ReadEventTriggered
        OfferResponseReportBlob* pOfferResponseReportBlob = 
            reinterpret_cast<OfferResponseReportBlob*>(deviceRead.InputReportBuffer);
        if (pOfferResponseReportBlob->status != FIRMWARE_UPDATE_OFFER_ACCEPT && 
            pOfferResponseReportBlob->status != FIRMWARE_UPDATE_OFFER_COMMAND_READY)
        {
            logger.Error("offer_not_accepted", {
                {"status", OfferStatusToString(pOfferResponseReportBlob->status)},
                {"statusCode", +pOfferResponseReportBlob->status},
                {"rejectReason", RejectReasonToString(pOfferResponseReportBlob->rrCode)},
                {"rejectCode", +pOfferResponseReportBlob->rrCode},
                {"token", +pOfferResponseReportBlob->token},
                {"reserved0", Hex(pOfferResponseReportBlob->reserved0)},
                {"reserved1", Hex(pOfferResponseReportBlob->reserved1)},
                {"reserved2", Hex(pOfferResponseReportBlob->reserved2)},
                {"reserved3", Hex(pOfferResponseReportBlob->reserved3)},
                {"response", HexBytes(deviceRead.InputReportBuffer, sizeof(OfferResponseReportBlob))}
            });
            goto Exit;
        }
        logger.Info("offer_accepted");
    }
    else
    {
        logger.Error("offer_response_timeout");
        goto Exit;
    }
    
    contentdata.sequenceNumber = 0;
    contentdata.address = 0;

    // First block
    contentdata.flags = FIRMWARE_UPDATE_FLAG_FIRST_BLOCK;
    UINT32 totalContentPacketCount = 0;
    UINT32 contentPacketsSent = 0;
    UINT32 totalContentBytes = 0;
    UINT32 contentBytesSent = 0;

    // Walk the entire file to see how many content packets need to be sent
    while (ProcessSrecBin(filePathStream, contentdata))
    {
        totalContentPacketCount++;
        totalContentBytes += contentdata.length;
    }

    // Reset stream to start
    filePathStream.clear();
    filePathStream.seekg(0, std::ios::beg);

    logger.Info("content_transfer_begin", {
        {"packets", totalContentPacketCount}
    });
    if (Progress)
    {
        Progress(0, totalContentBytes);
    }

    while (ProcessSrecBin(filePathStream, contentdata))
    {
        contentdata.flags = 0;
        if (contentPacketsSent == 0)
        {
            contentdata.flags = FIRMWARE_UPDATE_FLAG_FIRST_BLOCK;
        }
        
        report = ProtocolSettings.Reports[FWUpdateContent];
        contentdata.id = report.id;
        reportLength = report.size + 1;

        if (contentPacketsSent+1 == totalContentPacketCount)
        {
            // Last block
            contentdata.flags = FIRMWARE_UPDATE_FLAG_LAST_BLOCK;
        }

        // Send out the content
        if (HidCommands::SetOutputReport(deviceWrite, (char*)&contentdata, reportLength))
        {
#if defined(_DEBUG_HID_COMMANDS)
            logger.Info("content_send", {
                {"report", HexBytes((char*)&contentdata, reportLength)}
            });
#endif
        }
        else
        {
            logger.Error("content_send_failed", {
                {"address", Hex(contentdata.address)}
            });
            ret = FALSE;
            goto Exit;
        }


        BOOL waiting = TRUE;
        while (waiting)
        {
            UINT32 waitStatus2 = WaitForSingleObject(readEvent, READ_THREAD_TIMEOUT_MS);
            // If completionEvent was signaled, then a read just completed
            // so get the status and leave this loop and process the data 
            if (WAIT_OBJECT_0 == waitStatus2)
            {
                // ReadEventTriggered   
                ContentResponseReportBlob* pContentResponseReportBlob = 
                    reinterpret_cast<ContentResponseReportBlob*>(deviceRead.InputReportBuffer);
                if (pContentResponseReportBlob->status != FIRMWARE_UPDATE_SUCCESS)
                {
                    logger.Error("content_response_error", {
                        {"status", ContentResponseToString(pContentResponseReportBlob->status)},
                        {"statusCode", +pContentResponseReportBlob->status},
                        {"sequenceNumber", pContentResponseReportBlob->sequenceNumber},
                        {"command", HexBytes((char*)&contentdata, reportLength)},
                        {"response", HexBytes(deviceRead.InputReportBuffer, sizeof(ContentResponseReportBlob))}
                    });
                    goto Exit;
                }
                else if (pContentResponseReportBlob->sequenceNumber != contentdata.sequenceNumber)
                {
                    logger.Info("content_response_sequence_mismatch", {
                        {"expected", contentdata.sequenceNumber},
                        {"received", pContentResponseReportBlob->sequenceNumber}
                    });
                }
                else
                {
                    waiting = FALSE;
                }
            }
            else  
            {
                // timeout and therefore waiting longer.
                logger.Info("content_response_wait");
            }
        }

        contentdata.sequenceNumber++;
        contentPacketsSent++;
        contentBytesSent += contentdata.length;
        if (Progress)
        {
            Progress(contentBytesSent, totalContentBytes);
        }
    }

    // Make sure we sent 100% of packets
    if ((contentPacketsSent * 100.0 / totalContentPacketCount) < 100.0)
    {
        logger.Error("content_incomplete", {
            {"packets", contentPacketsSent},
            {"total", totalContentPacketCount}
        });
        ret = FALSE;
    }
    else
    {
        // Succeeded
        ret = TRUE;
    }

Exit:
    readContext.TerminateThread = TRUE;
    if (ReadThread)
    {
        CancelSynchronousIo(ReadThread);
    }

    if (deviceRead.hDevice != INVALID_HANDLE_VALUE)
    {
        CloseHandle(deviceRead.hDevice);
    }

    if (deviceWrite.hDevice != INVALID_HANDLE_VALUE)
    {
        CloseHandle(deviceWrite.hDevice);
    }
    filePathStream.close();
    return ret;
}
