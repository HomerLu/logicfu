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

    SRecParser.h

Abstract:
    
    Object for parsing SREC files.

Environment:

    User mode.

--*/

#pragma once

static BOOL ProcessSrecBin(std::ifstream& srecBinStream, FwUpdateCfu::ContentData& contentData)
{
    contentData.length = 0;

    // The file is raw payload; the destination address is the file offset.
    const std::streampos offset = srecBinStream.tellg();
    srecBinStream.read(reinterpret_cast<char*>(contentData.data), sizeof(contentData.data));
    const std::streamsize bytesRead = srecBinStream.gcount();
    if (bytesRead <= 0)
    {
        return FALSE;
    }

    contentData.address = static_cast<UINT32>(offset);
    contentData.length = static_cast<UINT8>(bytesRead);

    return TRUE;
}
