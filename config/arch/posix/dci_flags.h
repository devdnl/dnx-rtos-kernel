/*==============================================================================
@file    dci_flags.h

@author  Daniel Zorychta

@brief   DCI module configuration flags (POSIX simulator).

@note    MIT License

         Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

         Permission is hereby granted, free of charge, to any person obtaining
         a copy of this software and associated documentation files (the
         "Software"), to deal in the Software without restriction, including
         without limitation the rights to use, copy, modify, merge, publish,
         distribute, sublicense, and/or sell copies of the Software, and to
         permit persons to whom the Software is furnished to do so, subject to
         the following conditions:

         The above copyright notice and this permission notice shall be included
         in all copies or substantial portions of the Software.

         THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
         OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
         FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
         THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
         OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
         ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
         OTHER DEALINGS IN THE SOFTWARE.


==============================================================================*/

/*
 * NOTE: All flags defined as: __FLAG_NAME__ (with doubled underscore as suffix
 *       and prefix) are exported to the single configuration file
 *       (by using Configtool) when entire project configuration is exported.
 *       All other flag definitions and statements are ignored.
 */

#ifndef _DCI_FLAGS_H_
#define _DCI_FLAGS_H_

/*--
this:SetTitle("Home > Microcontroller > DCI", "The DCI module configuration.")
++*/

/*--
this:AddExtraWidget("Label", "DCI_POSIX_INFO", "Frames are read from the camera model of the board (dci.attach('DCI:<major>', camera), e.g. models/ov2640.lua). Without the model the driver returns the test image.")
--*/

/*--
this:AddWidget("Spinbox", 1, 4096, "Camera resolution X")
--*/
#define __DCI_CAM_RES_X__ 320

/*--
this:AddWidget("Spinbox", 1, 4096, "Camera resolution Y")
--*/
#define __DCI_CAM_RES_Y__ 240

/*--
this:AddWidget("Combobox", "Bytes per pixel (color)")
this:AddItem("1 Byte (luminance)", "1")
this:AddItem("2 Bytes (RGB565)", "2")
this:AddItem("3 Bytes (RGB888)", "3")
this:AddItem("4 Bytes (ARGB8888)", "4")
--*/
#define __DCI_BYTES_PER_PIXEL__ 2

/*--
this:AddWidget("Combobox", "JPEG format")
this:AddItem("Uncompressed video format", "_NO_")
this:AddItem("JPEG data transfer", "_YES_")
this:SetToolTip("JPEG data transfer: read() returns the length of the compressed\n"..
                "frame of the camera model (the test image is uncompressed only).")
--*/
#define __DCI_JPEG__ _NO_

/*--
this:AddWidget("Spinbox", 1024, 1048576, "JPEG transfer size [B]")
this:SetToolTip("JPEG mode only: maximal size of the compressed frame reported\n"..
                "by stat() (size of the buffer of the application).")
--*/
#define __DCI_JPEG_TRANSFER_SIZE__ 65536

/*--
this:AddWidget("Combobox", "Test image")
this:AddItem("Color bars", "0")
this:AddItem("Gray scale ramp", "1")
this:AddItem("Grid", "2")
this:SetToolTip("Image returned by the driver when the board has no camera model.\n"..
                "The image can be changed at driver initialization by the\n"..
                "configuration string: pattern=bars, pattern=gray, pattern=grid.")
--*/
#define __DCI_PATTERN__ 0

/*--
this:AddWidget("Spinbox", 0, 10000, "Frame time [ms]")
this:SetToolTip("Time of one frame (frame rate of the camera): read() waits this\n"..
                "time after the capture. 0: frames are returned immediately.\n"..
                "The time can be changed at driver initialization by the\n"..
                "configuration string: frame_time=<ms>.")
--*/
#define __DCI_FRAME_TIME_MS__ 0

#endif /* _DCI_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
