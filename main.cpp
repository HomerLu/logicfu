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

    Main.cpp

Abstract:
    
    This application implements the Component Firmware Update (CFU) 
    protocol for updating a device's firmware image.

Environment:

    User mode.

--*/

#include <stdio.h>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cwctype>
#include <iostream>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <type_traits>
#include <variant>
#include <tchar.h>
#include <clocale>
#include <time.h>
#include <stdlib.h>
#include <atlbase.h>
#include <Winver.h>
#include <windows.h>
#include <winternl.h>
#include <combaseapi.h>
#include "HidCommands.h"
#include "FwUpdate.h"
#include "Logger.h"

// Built-in defaults for the protocol settings. VID and PID have none: 0 matches any device.
#define USAGEPAGE                       0xFF07
#define USAGECOLLECTION                 0x31
#define VERSION_FEATURE_USAGE           0x62
#define CONTENT_OUTPUT_USAGE            0x61
#define CONTENT_RESPONSE_INPUT_USAGE    0x66
#define OFFER_OUTPUT_USAGE              0x8E
#define OFFER_RESPONSE_INPUT_USAGE      0x8A

struct CommandLineOptions
{
    // --jsonl, -j
    bool JsonLines = false;

    // --force-image-version, -f <Major>.<Minor>.<Build>
    bool bForceVersion = false;
    UINT32 ForceMajorVersion = 0;
    UINT32 ForceMinorVersion = 0;
    UINT32 ForceBuildNumber = 0;

    // --force-ignore-version, -v
    bool ForceIgnoreVersion = false;

    // --force-immediate-reset, -i
    bool ForceReset = false;

    // --token, -t <Token>
    std::optional<UINT8> Token;

    // --show-device: show the version of the device without updating it
    bool ShowDevice = false;

    // --vid <Vid>, --pid <Pid> (-p): filter devices; override the settings files when given
    bool bVid = false;
    UINT16 Vid = 0;
    bool bPid = false;
    UINT16 Pid = 0;

    // --serial-number, -s <SerialNumber>: only use the device with this serial number; empty when not given
    std::wstring SerialNumber;

    // --wait-for-device, -w <Seconds>: how long to wait for a device to appear
    UINT32 WaitSeconds = 0;

    UINT32 BlockDelayMs = 0;

    // --stop-at <Percentage>
    std::optional<UINT32> StopAtPercent;

    // --config, -c <protocolSettingsPath>; empty when not given
    std::wstring SettingsPath;

    // <binfile>: when set, the device is updated with this firmware image
    std::wstring SrecBinPath;
};

// Forward declaration
void Usage();

// Splits argv into "--" options and positional arguments (argv[0] is kept as the first positional).
_Check_return_
BOOL ParseCommandLine(
    _In_ const int argc,
    _In_ TCHAR* argv[],
    _Out_ CommandLineOptions& options,
    _Out_ std::vector<TCHAR*>& positional
);

_Check_return_
HRESULT FwUpdateMain(
    __in const CommandLineOptions& options
    );   

_Check_return_
HRESULT FwUpdateVersionRequest(
    __in const CommandLineOptions& options
);

// Settings file read when it exists, between the built-in defaults and the -c file.
static const wchar_t DefaultSettingsPath[] = L"logicfu.ini";

_Check_return_
BOOL ReadProtocolSettingsFile(
    _In_ const std::wstring& settingsPath,
    _In_ bool required,
    _Inout_ FwUpdateCfu::CfuHidDeviceConfiguration& protocolSettings
);

_Check_return_
BOOL LoadProtocolSettings(
    _In_ const CommandLineOptions& options,
    _Out_ FwUpdateCfu::CfuHidDeviceConfiguration& protocolSettings
);

_Check_return_
BOOL ReadFirmwareVersion(
    _In_ const std::wstring& binPath,
    _Out_ UINT32& majorVersion,
    _Out_ UINT32& minorVersion,
    _Out_ UINT32& buildNumber,
    _Out_ std::string& projectName
);

LONG _cdecl _tmain(
    int argc,
    TCHAR* argv[])
/*++

Routine Description:

    Creates an instance of the CFU object if it does not exits.

Arguments:
    
    argc -- Number of arguments
    argv -- Array of input parameters.

Return Value:

  Main return code, or NULL on failure.

--*/
{
    HRESULT hr = E_FAIL;
    LONG ret = 0;

#if defined(_DEBUG)
    for (int i = 1; i < argc; i++)
    {
        wprintf(L"Argv #%d is: %ws\n", i, argv[i]);
    }
#endif

    CommandLineOptions options;
    std::vector<TCHAR*> positional;
    if (!ParseCommandLine(argc, argv, options, positional))
    {
        Usage();
        return E_INVALIDARG;
    }

    if (!options.ShowDevice && options.SrecBinPath.empty())
    {
        Usage();
        return 0;
    }

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr))
    {
        logger.Error("co_initialize_failed", {
            {"hresult", Hex(static_cast<uint32_t>(hr), 8)}
        });
        ret = FALSE;
        goto Exit;
    }

    // Finding a device prints its version, so listing devices is all the version request does.
    if (options.SrecBinPath.empty())
    {
        ret = FwUpdateVersionRequest(options);
    }
    else
    {
        ret = FwUpdateMain(options);
    }

Exit:
    if (SUCCEEDED(hr))
    {
        CoUninitialize();
    }
    return ret;
}

static std::string GetOwnVersionString()
/*++

Routine Description:

    Reads the file version from this executable's version resource
    (logicfu.rc), so Usage() always matches Properties > Details.

Return Value:

    "Major.Minor.Build.Revision", or "unknown" if it cannot be read.

--*/
{
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (len == 0 || len >= ARRAYSIZE(path))
    {
        return "unknown";
    }

    DWORD size = GetFileVersionInfoSizeW(path, nullptr);
    if (size == 0)
    {
        return "unknown";
    }

    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path, 0, size, data.data()))
    {
        return "unknown";
    }

    VS_FIXEDFILEINFO* info = nullptr;
    UINT infoLen = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<LPVOID*>(&info), &infoLen) ||
        info == nullptr || infoLen < sizeof(VS_FIXEDFILEINFO))
    {
        return "unknown";
    }

    char buffer[64] = {};
    sprintf_s(buffer, "%u.%u.%u.%u",
        HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
        HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    return buffer;
}

void Usage()
/*++

Routine Description:

    Displays usage for this tool.

Arguments:
    

Return Value:

--*/
{
    printf("\nlogicfu.exe version %s\n", GetOwnVersionString().c_str());
    printf("\n"
        "USAGE:\n"
        "    logicfu.exe <binfile> [options]\n"
        "    logicfu.exe --show-device [options]\n"
        "        <binfile>  Update the device with this firmware image (raw payload).\n"
        "\n"
        "OPTIONS (accepted anywhere after the program name):\n"
        "    -c, --config <protocolSettingsPath>\n"
        "        Protocol settings file, applied over logicfu.ini (if present)\n"
        "        and the built-in defaults\n"
        "    --show-device\n"
        "        Show the version of the device\n"
        "    -j, --jsonl\n"
        "        Emit messages as JSON Lines on stdout (errors are also printed to stderr)\n"
        "    -f, --force-image-version <Major>.<Minor>.<Build>\n"
        "        Use this version instead of the one read from the firmware image\n"
        "    -v, --force-ignore-version\n"
        "        Ask the device to bypass version checking\n"
        "    -i, --force-immediate-reset\n"
        "        Ask the device to reset right after the update completes\n"
        "    -t, --token <Token>\n"
        "        Override the offer token (0-255, decimal or 0x hex, built-in default 0x55)\n"
        "    --block-delay <Milliseconds>\n"
        "        Wait between acknowledged CFU content blocks (decimal milliseconds, default 0)\n"
        "    --stop-at <Percentage>\n"
        "        Interrupt the update at or above this percentage (0-100)\n"
        "    --vid <Vid>\n"
        "        Only use devices with this USB vendor ID (hex starting with 0x, e.g. --vid 0x046D)\n"
        "        Any vendor ID if not specified\n"
        "    -p, --pid <Pid>\n"
        "        Only use devices with this USB product ID (hex starting with 0x, e.g. --pid 0x0999)\n"
        "        Any product ID if not specified\n"
        "    -s, --serial-number <SerialNumber>\n"
        "        Only use the device with this serial number (e.g. -s ABC12345)\n"
        "        Any serial number if not specified\n"
        "    -w, --wait-for-device <Seconds>\n"
        "        Wait up to this many seconds for a device; stops as soon as one is found\n"
        "        (decimal, default 0: do not wait)\n"
        "\n");
}

// Parses exactly "<Major>.<Minor>.<Build>", each a decimal number that fits in UINT32.
static BOOL
ParseVersionText(
    _In_z_ const wchar_t* Text,
    _Out_ UINT32& Major,
    _Out_ UINT32& Minor,
    _Out_ UINT32& Build)
{
    UINT32* parts[3] = { &Major, &Minor, &Build };
    const wchar_t* p = Text;

    for (int n = 0; n < 3; n++)
    {
        if (*p < L'0' || *p > L'9')
        {
            return FALSE;
        }

        UINT64 value = 0;
        while (*p >= L'0' && *p <= L'9')
        {
            value = value * 10 + static_cast<UINT64>(*p - L'0');
            if (value > MAXUINT32)
            {
                return FALSE;
            }
            p++;
        }
        *parts[n] = static_cast<UINT32>(value);

        if (n < 2)
        {
            if (*p != L'.')
            {
                return FALSE;
            }
            p++;
        }
    }

    return *p == L'\0';
}

// Parses an unsigned 8-bit number, decimal or 0x-prefixed hex.
static BOOL
ParseDecimalOrHexByte(
    _In_z_ const wchar_t* Text,
    _Out_ UINT8& Value)
{
    Value = 0;

    int base = 10;
    if (Text[0] == L'0' && (Text[1] == L'x' || Text[1] == L'X'))
    {
        base = 16;
        Text += 2;
    }

    // wcstoul would also accept leading spaces and signs.
    if (!iswxdigit(*Text) || (base == 10 && !iswdigit(*Text)))
    {
        return FALSE;
    }

    wchar_t* end = nullptr;
    errno = 0;
    const unsigned long value = wcstoul(Text, &end, base);
    if (errno != 0 || *end != L'\0' || value > MAXUINT8)
    {
        return FALSE;
    }

    Value = static_cast<UINT8>(value);
    return TRUE;
}

// Parses a 0x-prefixed hex number that fits in the unsigned destination type.
template <typename T>
static BOOL
ParseHex(
    _In_z_ const wchar_t* Text,
    _Out_ T& Value)
{
    Value = 0;

    if (Text[0] != L'0' || (Text[1] != L'x' && Text[1] != L'X'))
    {
        return FALSE;
    }
    Text += 2;

    // wcstoul would also accept leading spaces and signs.
    if (!iswxdigit(*Text))
    {
        return FALSE;
    }

    wchar_t* end = nullptr;
    errno = 0;
    const unsigned long value = wcstoul(Text, &end, 16);
    if (errno != 0 || *end != L'\0' || value > static_cast<unsigned long>((std::numeric_limits<T>::max)()))
    {
        return FALSE;
    }

    Value = static_cast<T>(value);
    return TRUE;
}

template <typename T>
_Success_(return != FALSE)
static BOOL
ParseHex(
    _In_z_ const wchar_t* Text,
    _Out_ std::optional<T>& Value)
{
    T parsed = 0;
    if (!ParseHex(Text, parsed))
    {
        return FALSE;
    }

    Value = parsed;
    return TRUE;
}

// Parses an unsigned decimal number that fits in UINT32.
static BOOL
ParseUnsignedDecimal(
    _In_z_ const wchar_t* Text,
    _Out_ UINT32& Value)
{
    Value = 0;

    if (*Text < L'0' || *Text > L'9')
    {
        return FALSE;
    }

    UINT64 value = 0;
    for (; *Text >= L'0' && *Text <= L'9'; Text++)
    {
        value = value * 10 + static_cast<UINT64>(*Text - L'0');
        if (value > MAXUINT32)
        {
            return FALSE;
        }
    }

    if (*Text != L'\0')
    {
        return FALSE;
    }

    Value = static_cast<UINT32>(value);
    return TRUE;
}

_Check_return_
BOOL
ParseCommandLine(
    _In_ const int argc,
    _In_ TCHAR* argv[],
    _Out_ CommandLineOptions& options,
    _Out_ std::vector<TCHAR*>& positional)
/*++

Routine Description:

    Separates options ("--xxx" and "-j") from positional arguments.

Arguments:

    argc       -- Number of command line arguments.
    argv       -- Command line arguments.
    options    -- Parsed options.
    positional -- Remaining arguments, in order, starting with argv[0].

Return Value:

    TRUE on success, FALSE if an unknown option, an invalid option value or an
    extra argument was found.
--*/
{
    options = CommandLineOptions();
    positional.clear();
    positional.push_back(argv[0]);

    for (int i = 1; i < argc; i++)
    {
        if (StringUtil::comparewsi(argv[i], L"--jsonl") || StringUtil::comparewsi(argv[i], L"-j"))
        {
            options.JsonLines = true;
        }
        else if (StringUtil::comparewsi(argv[i], L"--force-image-version") || StringUtil::comparewsi(argv[i], L"-f"))
        {
            if (i + 1 >= argc ||
                !ParseVersionText(argv[i + 1], options.ForceMajorVersion, options.ForceMinorVersion, options.ForceBuildNumber))
            {
                fwprintf(stderr, L"Option \"%s\" requires <Major>.<Minor>.<Build>\n", argv[i]);
                return FALSE;
            }
            options.bForceVersion = true;
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--force-ignore-version") || StringUtil::comparewsi(argv[i], L"-v"))
        {
            options.ForceIgnoreVersion = true;
        }
        else if (StringUtil::comparewsi(argv[i], L"--force-immediate-reset") || StringUtil::comparewsi(argv[i], L"-i"))
        {
            options.ForceReset = true;
        }
        else if (StringUtil::comparewsi(argv[i], L"--show-device"))
        {
            options.ShowDevice = true;
        }
        else if (StringUtil::comparewsi(argv[i], L"--config") || StringUtil::comparewsi(argv[i], L"-c"))
        {
            if (i + 1 >= argc)
            {
                fwprintf(stderr, L"Option \"%s\" requires a protocol settings file path\n", argv[i]);
                return FALSE;
            }
            options.SettingsPath = argv[i + 1];
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--token") || StringUtil::comparewsi(argv[i], L"-t"))
        {
            UINT8 token = 0;
            if (i + 1 >= argc || !ParseDecimalOrHexByte(argv[i + 1], token))
            {
                fwprintf(stderr, L"Option \"%s\" requires a number from 0 to 255 (decimal or 0x hex)\n", argv[i]);
                return FALSE;
            }
            options.Token = token;
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--vid"))
        {
            if (i + 1 >= argc || !ParseHex(argv[i + 1], options.Vid))
            {
                fwprintf(stderr, L"Option \"%s\" requires a hex number from 0x0 to 0xFFFF starting with 0x\n", argv[i]);
                return FALSE;
            }
            options.bVid = true;
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--pid") || StringUtil::comparewsi(argv[i], L"-p"))
        {
            if (i + 1 >= argc || !ParseHex(argv[i + 1], options.Pid))
            {
                fwprintf(stderr, L"Option \"%s\" requires a hex number from 0x0 to 0xFFFF starting with 0x\n", argv[i]);
                return FALSE;
            }
            options.bPid = true;
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--serial-number") || StringUtil::comparewsi(argv[i], L"-s"))
        {
            if (i + 1 >= argc || argv[i + 1][0] == L'\0' || wcslen(argv[i + 1]) > MAX_SERIAL_NUMBER_LENGTH)
            {
                fwprintf(stderr, L"Option \"%s\" requires a serial number of 1 to %d characters\n", argv[i], MAX_SERIAL_NUMBER_LENGTH);
                return FALSE;
            }
            options.SerialNumber = argv[i + 1];
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--wait-for-device") || StringUtil::comparewsi(argv[i], L"-w"))
        {
            if (i + 1 >= argc || !ParseUnsignedDecimal(argv[i + 1], options.WaitSeconds))
            {
                fwprintf(stderr, L"Option \"%s\" requires a number of seconds (decimal)\n", argv[i]);
                return FALSE;
            }
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--block-delay"))
        {
            if (i + 1 >= argc || !ParseUnsignedDecimal(argv[i + 1], options.BlockDelayMs) ||
                options.BlockDelayMs == INFINITE)
            {
                fwprintf(stderr, L"Option \"%s\" requires decimal milliseconds from 0 to 4294967294\n", argv[i]);
                return FALSE;
            }
            i++;
        }
        else if (StringUtil::comparewsi(argv[i], L"--stop-at"))
        {
            UINT32 percent = 0;
            if (i + 1 >= argc || !ParseUnsignedDecimal(argv[i + 1], percent) || percent > 100)
            {
                fwprintf(stderr, L"Option \"%s\" requires a decimal integer from 0 to 100\n", argv[i]);
                return FALSE;
            }
            options.StopAtPercent = percent;
            i++;
        }
        else if (wcsncmp(argv[i], L"--", 2) == 0)
        {
            fwprintf(stderr, L"Unknown option \"%s\"\n", argv[i]);
            return FALSE;
        }
        else
        {
            positional.push_back(argv[i]);
        }
    }

    // positional is [program, optional binfile].
    if (positional.size() > 2)
    {
        fwprintf(stderr, L"Unexpected argument \"%s\"\n", positional[2]);
        return FALSE;
    }

    if (positional.size() == 2)
    {
        options.SrecBinPath = positional[1];
    }

    return TRUE;
}

// Looks for devices, retrying until one is found or WaitSeconds have passed.
// On success DeviceInterfaces is not empty.
static HRESULT
RetrieveDevices(
    _In_ const CommandLineOptions& Options,
    _Inout_ FwUpdateCfu::CfuHidDeviceConfiguration& ProtocolSettings,
    _Out_ std::vector<FwUpdateCfu::PathAndVersion>& DeviceInterfaces)
{
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(Options.WaitSeconds) * 1000;
    bool waiting = false;
    HRESULT hr = S_OK;

    for (;;)
    {
        hr = FwUpdateCfu::GetInstance()->RetrieveDevicesWithVersions(DeviceInterfaces, ProtocolSettings);
        if (SUCCEEDED(hr) && !DeviceInterfaces.empty())
        {
            return hr;
        }

        const ULONGLONG now = GetTickCount64();
        if (now >= deadline)
        {
            break;
        }

        if (!waiting)
        {
            logger.Info("waiting_for_device", {
                {"seconds", Options.WaitSeconds}
            });
            waiting = true;
        }

        const ULONGLONG remaining = deadline - now;
        Sleep(static_cast<DWORD>(remaining < 500 ? remaining : 500));
    }

    return SUCCEEDED(hr) ? HRESULT_FROM_WIN32(ERROR_NOT_FOUND) : hr;
}

_Check_return_
HRESULT 
FwUpdateVersionRequest(
    __in const CommandLineOptions& options
)
/*++

Routine Description:

    Get the version of the firmware.

Arguments:
    
    options -- Parsed command line options.

Return Value:

    S_OK on success or underlying failure code.
--*/
{
    HRESULT hr = S_OK;
    FwUpdateCfu::VersionFormat version = { 0 };
    std::vector<FwUpdateCfu::PathAndVersion> deviceInterfaces;
    FwUpdateCfu::CfuHidDeviceConfiguration protocolSettings = { 0 };

    if (!LoadProtocolSettings(options, protocolSettings))
    {
        hr = E_FAIL;
        goto Exit;
    }

    hr = RetrieveDevices(options, protocolSettings, deviceInterfaces);
    if (FAILED(hr))
    {
        logger.Error("device_not_found");
        goto Exit;
    }

Exit: 
    return hr;
}

_Check_return_
HRESULT 
FwUpdateMain(
    __in const CommandLineOptions& options) 
/*++

Routine Description:

    Called from main.

Arguments:
    
    options -- Parsed command line options; SrecBinPath is the firmware image to send.

Return Value:

    S_OK on success or underlying failure code.
--*/
{
    HRESULT hr = S_OK;
    FwUpdateCfu::CfuHidDeviceConfiguration protocolSettings = { 0 };
    FwUpdateCfu::VersionFormat version = { 0 };
    const wchar_t* pInterface = NULL;
    std::vector<FwUpdateCfu::PathAndVersion> deviceInterfaces;
    FwUpdateCfu* cfu = NULL;
    UINT32 MajorVersion = 0;
    UINT32 MinorVersion = 0;
    UINT32 BuildNumber = 0;
    std::string ProjectName;
    BOOL bVersionRead = FALSE;

    // Declared before the first goto so it is not jumped over.
    double lastLoggedPercent = -1.0;
    FwUpdateCfu::ProgressCallback onProgress =
        [&lastLoggedPercent, &options](UINT32 bytesSent, UINT32 totalBytes)
    {
        const double percent = totalBytes == 0 ? 0.0 : bytesSent * 100.0 / totalBytes;

        // Report each whole-percent step once.
        if (bytesSent != 0 && percent >= static_cast<int>(lastLoggedPercent + 1))
        {
            logger.Info("content_progress", {
                {"percent", std::round(percent * 10.0) / 10.0}
            });
            lastLoggedPercent = percent;
        }

        if (options.StopAtPercent && percent >= *options.StopAtPercent)
        {
            logger.Info("content_transfer_interrupted", {
                {"percent", percent},
                {"stopAt", *options.StopAtPercent}
            });
            TerminateProcess(GetCurrentProcess(), ERROR_CANCELLED);
        }

        if (options.BlockDelayMs != 0 && bytesSent > 0 && bytesSent < totalBytes)
        {
            Sleep(options.BlockDelayMs);
        }
    };

    if (!LoadProtocolSettings(options, protocolSettings))
    {
        hr = E_FAIL;
        goto Exit;
    }

    bVersionRead = ReadFirmwareVersion(options.SrecBinPath, MajorVersion, MinorVersion, BuildNumber, ProjectName);
    if (bVersionRead)
    {
        logger.Info("firmware_version", {
            {"major", MajorVersion},
            {"minor", MinorVersion},
            {"build", BuildNumber},
            {"project", ProjectName}
        });
    }
    if (protocolSettings.OfferForceImageVersion)
    {
        MajorVersion = protocolSettings.OfferForceImageVersion->Major;
        MinorVersion = protocolSettings.OfferForceImageVersion->Minor;
        BuildNumber = protocolSettings.OfferForceImageVersion->Build;
        logger.Info("forced_firmware_version", {
            {"major", MajorVersion},
            {"minor", MinorVersion},
            {"build", BuildNumber}
        });
    }
    else if (!bVersionRead)
    {
        logger.Error("firmware_version_not_found", {
            {"path", options.SrecBinPath.c_str()}
        });
        hr = E_FAIL;
        goto Exit;
    }

    // The offer stores Major and Minor in 8 bits and Build in 16 bits.
    if (MajorVersion > MAXUINT8 || MinorVersion > MAXUINT8 || BuildNumber > MAXUINT16)
    {
        logger.Error("firmware_version_out_of_range", {
            {"major", MajorVersion},
            {"minor", MinorVersion},
            {"build", BuildNumber}
        });
        hr = E_INVALIDARG;
        goto Exit;
    }

    hr = RetrieveDevices(options, protocolSettings, deviceInterfaces);
    if (FAILED(hr)) 
    {
        logger.Error("device_not_found");
        goto Exit;
    }

    // Only the first device is updated.
    pInterface = deviceInterfaces[0].devicePath.c_str();
    version = deviceInterfaces[0].version.version;
    logger.Info("processing_offer", {
        {"device", pInterface}
    });

    BOOL returnVal = FALSE;

    // Prevent Windows from sleeping in the middle of the update
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED);

    LARGE_INTEGER freq;
    LARGE_INTEGER startFWTime;
    LARGE_INTEGER stopFWTime;

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&startFWTime);

    returnVal = FwUpdateCfu::GetInstance()->FwUpdateOfferSrec(protocolSettings, 
                                       options.SrecBinPath.c_str(), 
                                       pInterface, 
                                       protocolSettings.OfferForceIgnoreVersion,
                                       protocolSettings.OfferForceImmediateReset,
                                       static_cast<UINT8>(MajorVersion),
                                       static_cast<UINT8>(MinorVersion),
                                       static_cast<UINT16>(BuildNumber),
                                       onProgress);
    if (returnVal)
    {
        QueryPerformanceCounter(&stopFWTime);
        logger.Info("fw_update_completed", {
            {"seconds", std::round((stopFWTime.QuadPart - startFWTime.QuadPart) * 10.0 / freq.QuadPart) / 10.0}
        });
        hr = S_OK;
    }
    else
    {
        logger.Error("fw_update_not_performed", {
            {"path", options.SrecBinPath.c_str()}
        });
        hr = E_FAIL;
    }

    // Allows Windows to do sleep/hibernate again
    SetThreadExecutionState(ES_CONTINUOUS);

Exit:
    return hr;
}

_Check_return_
BOOL 
ReadProtocolSettingsFile(
    _In_ const std::wstring& SettingsPath,
    _In_ bool Required,
    _Inout_ FwUpdateCfu::CfuHidDeviceConfiguration& ProtocolSettings)
/*++

Routine Description:

    Reads the settings file.

Arguments:
    
    SettingsPath     -- Path to the input settings file.
    Required         -- FALSE to treat a missing file as success.
    ProtocolSettings -- Only the values present in the file are overwritten.

Return Value:

    TRUE if the file was read, or is missing and not Required. FALSE if it
    cannot be opened or a value is invalid.

--*/
{
    std::ifstream configStream(SettingsPath);
    if (!configStream.is_open())
    {
        if (!Required)
        {
            return TRUE;
        }

        fwprintf(stderr, L"Failed to open settings file \"%s\"\n", SettingsPath.c_str());
        return FALSE;
    }

    struct Setting
    {
        const char* Section;
        const char* Key;
        std::variant<UINT8*, UINT16*, UINT32*, bool*, std::optional<UINT16>*,
                     std::optional<FwUpdateCfu::ImageVersion>*> Target;
    };
    const Setting settings[] =
    {
        { "Device",  "VID",                          &ProtocolSettings.Vid },
        { "Device",  "PID",                          &ProtocolSettings.Pid },
        { "Device",  "UsagePage",                    &ProtocolSettings.UsagePage },
        { "Device",  "UsageCollection",              &ProtocolSettings.UsageTlc },
        { "Reports", "VersionFeatureUsage",          &ProtocolSettings.Reports[FwUpdateCfu::FwUpdateVersion].Usage },
        { "Reports", "ContentOutputUsage",           &ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContent].Usage },
        { "Reports", "ContentResponseInputUsage",    &ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContentResponse].Usage },
        { "Reports", "OfferOutputUsage",             &ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOffer].Usage },
        { "Reports", "OfferResponseInputUsage",      &ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOfferResponse].Usage },
        { "Offer",   "ComponentId",                  &ProtocolSettings.OfferComponentId },
        { "Offer",   "CompatVariantMask",            &ProtocolSettings.OfferCompatVariantMask },
        { "Offer",   "Token",                        &ProtocolSettings.OfferToken },
        { "Offer",   "PlatformId",                   &ProtocolSettings.OfferPlatformId },
        { "Offer",   "ForceImmediateReset",          &ProtocolSettings.OfferForceImmediateReset },
        { "Offer",   "ForceIgnoreVersion",           &ProtocolSettings.OfferForceIgnoreVersion },
        { "Offer",   "ForceImageVersion",            &ProtocolSettings.OfferForceImageVersion },
    };

    auto trim = [](const std::string& s) -> std::string
    {
        const size_t first = s.find_first_not_of(" \t\r");
        const size_t last = s.find_last_not_of(" \t\r");
        return (first == std::string::npos) ? std::string() : s.substr(first, last - first + 1);
    };

    std::string line;
    std::string section;
    int lineNumber = 0;
    while (std::getline(configStream, line))
    {
        lineNumber++;

        // Skip a UTF-8 byte order mark written by some editors.
        if (lineNumber == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0)
        {
            line.erase(0, 3);
        }

        // ';' and '#' start a comment, either on its own line or after a value.
        const size_t comment = line.find_first_of(";#");
        if (comment != std::string::npos)
        {
            line.erase(comment);
        }
        line = trim(line);
        if (line.empty())
        {
            continue;
        }

        if (line.front() == '[')
        {
            const size_t close = line.find(']');
            section = (close == std::string::npos) ? std::string() : trim(line.substr(1, close - 1));
            continue;
        }

        const size_t equals = line.find('=');
        if (equals == std::string::npos)
        {
            continue;
        }

        const std::string key = trim(line.substr(0, equals));
        const std::string text = trim(line.substr(equals + 1));

        const Setting* matchedSetting = nullptr;
        for (const Setting& setting : settings)
        {
            if (StringUtil::comparecsi(section.c_str(), setting.Section) &&
                StringUtil::comparecsi(key.c_str(), setting.Key))
            {
                matchedSetting = &setting;
                break;
            }
        }

        if (matchedSetting == nullptr)
        {
            continue;
        }

        const std::wstring wideText(text.begin(), text.end());
        const char* expected = "a 0x-prefixed hex number within the field's range is required";
        const BOOL parsed = std::visit([&](auto* target)
        {
            if constexpr (std::is_same_v<decltype(target), std::optional<FwUpdateCfu::ImageVersion>*>)
            {
                expected = "expected Major.Minor.Build (Major and Minor 0-255, Build 0-65535)";
                FwUpdateCfu::ImageVersion version{};
                if (!ParseVersionText(wideText.c_str(), version.Major, version.Minor, version.Build) ||
                    version.Major > MAXUINT8 || version.Minor > MAXUINT8 || version.Build > MAXUINT16)
                {
                    return FALSE;
                }
                *target = version;
                return TRUE;
            }
            else
            {
                if constexpr (std::is_same_v<decltype(target), UINT8*>)
                {
                    if (target == &ProtocolSettings.OfferToken || target == &ProtocolSettings.OfferComponentId)
                    {
                        expected = "expected 0-255 in decimal or 0x-prefixed hexadecimal";
                        return ParseDecimalOrHexByte(wideText.c_str(), *target);
                    }
                }
                if constexpr (std::is_same_v<decltype(target), bool*>)
                {
                    expected = "expected 0 or 1 in decimal or 0x-prefixed hexadecimal";
                    UINT32 decimal = 0;
                    if (ParseUnsignedDecimal(wideText.c_str(), decimal) && decimal <= 1)
                    {
                        *target = decimal == 1;
                        return TRUE;
                    }
                }
                return ParseHex(wideText.c_str(), *target);
            }
        }, matchedSetting->Target);
        if (!parsed)
        {
            fprintf(stderr, "Invalid value \"%s\" for [%s] %s at line %d of \"%ls\": %s\n",
                    text.c_str(), section.c_str(), key.c_str(), lineNumber, SettingsPath.c_str(), expected);
            return FALSE;
        }
    }
    configStream.close();
    return TRUE;
}

static void
SetDefaultProtocolSettings(
    _Out_ FwUpdateCfu::CfuHidDeviceConfiguration& ProtocolSettings)
{
    ProtocolSettings = {};

    ProtocolSettings.UsagePage = USAGEPAGE;
    ProtocolSettings.UsageTlc = USAGECOLLECTION;
    ProtocolSettings.OfferComponentId = 1;
    ProtocolSettings.OfferCompatVariantMask = 0xFFFFFFFF;
    ProtocolSettings.OfferToken = 1;

    ProtocolSettings.Reports[FwUpdateCfu::FwUpdateVersion].Usage = VERSION_FEATURE_USAGE;
    ProtocolSettings.Reports[FwUpdateCfu::FwUpdateVersion].inOutFeature = HidP_Feature;
    ProtocolSettings.Reports[FwUpdateCfu::FwUpdateVersion].size = 60; //bytes

    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContent].Usage = CONTENT_OUTPUT_USAGE;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContent].inOutFeature = HidP_Output;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContent].size = 60; //bytes

    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContentResponse].Usage = CONTENT_RESPONSE_INPUT_USAGE;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContentResponse].inOutFeature = HidP_Input;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateContentResponse].size = 16; //bytes

    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOffer].Usage = OFFER_OUTPUT_USAGE;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOffer].inOutFeature = HidP_Output;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOffer].size = 16; //bytes

    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOfferResponse].Usage = OFFER_RESPONSE_INPUT_USAGE;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOfferResponse].inOutFeature = HidP_Input;
    ProtocolSettings.Reports[FwUpdateCfu::FWUpdateOfferResponse].size = 16; //bytes
}

_Check_return_
BOOL
LoadProtocolSettings(
    _In_ const CommandLineOptions& Options,
    _Out_ FwUpdateCfu::CfuHidDeviceConfiguration& ProtocolSettings)
/*++

Routine Description:

    Builds the protocol settings. Later sources override earlier ones:
    built-in defaults, logicfu.ini (if present), the -c file, the command line.

Arguments:

    Options          -- Parsed command line options.
    ProtocolSettings -- Resulting settings.

Return Value:

    TRUE on success, FALSE if the -c file cannot be opened or a settings file
    has an invalid value.
--*/
{
    SetDefaultProtocolSettings(ProtocolSettings);

    if (!ReadProtocolSettingsFile(DefaultSettingsPath, false, ProtocolSettings))
    {
        return FALSE;
    }

    if (!Options.SettingsPath.empty() &&
        !ReadProtocolSettingsFile(Options.SettingsPath, true, ProtocolSettings))
    {
        return FALSE;
    }

    if (Options.bVid)
    {
        ProtocolSettings.Vid = Options.Vid;
    }
    if (Options.bPid)
    {
        ProtocolSettings.Pid = Options.Pid;
    }
    ProtocolSettings.OfferToken = Options.Token.value_or(ProtocolSettings.OfferToken);
    ProtocolSettings.OfferForceImmediateReset = Options.ForceReset || ProtocolSettings.OfferForceImmediateReset;
    ProtocolSettings.OfferForceIgnoreVersion = Options.ForceIgnoreVersion || ProtocolSettings.OfferForceIgnoreVersion;
    if (Options.bForceVersion)
    {
        ProtocolSettings.OfferForceImageVersion = FwUpdateCfu::ImageVersion{
            Options.ForceMajorVersion, Options.ForceMinorVersion, Options.ForceBuildNumber
        };
    }
    wcscpy_s(ProtocolSettings.SerialNumber, Options.SerialNumber.c_str());

    if (Options.JsonLines)
    {
        logger.SetJsonOutput(true);
    }

    return TRUE;
}

_Check_return_
BOOL
ReadFirmwareVersion(
    _In_ const std::wstring& BinPath,
    _Out_ UINT32& MajorVersion,
    _Out_ UINT32& MinorVersion,
    _Out_ UINT32& BuildNumber,
    _Out_ std::string& ProjectName)
/*++

Routine Description:

    Scans the firmware image for "VERSIONMAGIC<x.y.z>ProjectName" and returns
    x, y, z as major, minor and build number. ProjectName is the run of letters,
    digits, '_' and '-' that follows '>'.

Arguments:

    BinPath      -- Path to the firmware image.
    MajorVersion -- Major version (x).
    MinorVersion -- Minor version (y).
    BuildNumber  -- Build number (z).
    ProjectName  -- Project name following the version.

Return Value:

    TRUE if a well-formed version pattern was found, otherwise FALSE.
--*/
{
    MajorVersion = 0;
    MinorVersion = 0;
    BuildNumber = 0;
    ProjectName.clear();

    std::ifstream stream(BinPath, std::ios::binary);
    if (!stream)
    {
        logger.Error("open_firmware_file_failed", {
            {"path", BinPath.c_str()}
        });
        return FALSE;
    }

    const std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    const std::string magic = "VERSIONMAGIC<";

    // A malformed match (e.g. the literal embedded in code) is skipped, not fatal.
    for (size_t pos = content.find(magic); pos != std::string::npos; pos = content.find(magic, pos + 1))
    {
        size_t i = pos + magic.size();
        UINT32 numbers[3] = { 0 };
        bool valid = true;

        for (int n = 0; n < 3 && valid; n++)
        {
            const size_t digitsStart = i;
            UINT64 value = 0;
            while (i < content.size() && std::isdigit(static_cast<unsigned char>(content[i])))
            {
                value = value * 10 + static_cast<UINT64>(content[i] - '0');
                if (value > MAXUINT32)
                {
                    valid = false;
                    break;
                }
                i++;
            }

            const char terminator = (n < 2) ? '.' : '>';
            if (!valid || i == digitsStart || i >= content.size() || content[i] != terminator)
            {
                valid = false;
                break;
            }

            numbers[n] = static_cast<UINT32>(value);
            i++;
        }

        if (!valid)
        {
            continue;
        }

        const size_t nameStart = i;
        while (i < content.size() &&
               (std::isalnum(static_cast<unsigned char>(content[i])) || content[i] == '_' || content[i] == '-'))
        {
            i++;
        }

        if (i == nameStart)
        {
            continue;
        }

        MajorVersion = numbers[0];
        MinorVersion = numbers[1];
        BuildNumber = numbers[2];
        ProjectName = content.substr(nameStart, i - nameStart);
        return TRUE;
    }

    return FALSE;
}
