/*==============================================================================
File    romfs_flags.h

Author  Daniel Zorychta

Brief   ROM File System

        MIT License

        Copyright (C) 2018 Daniel Zorychta <daniel.zorychta@gmail.com>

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
 * NOTE: All flags defined as: __FLAG_NAME__ (with doubled underscore as prefix
 *       and suffix) are exported to the single configuration file
 *       (by using Configtool) when entire project configuration is exported.
 *       All other flag definitions and statements are ignored.
 */

#ifndef _ROMFS_FLAGS_H_
#define _ROMFS_FLAGS_H_

/*--
this:SetTitle("Home > File Systems > romfs", "The romfs file system configuration.")
++*/

/*--
this:AddWidget("Combobox", "Add executable flag in regular files")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
--*/
#define __ROMFS_CFG_EXEC_FILES__ _YES_

/*--
this:AddWidget("Combobox", "Compressed files")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("Support of compressed files (FastLZ blocks) created by mkfpkg.py -c (ROMFS configuration\n"..
                "of the workspace: compression). Code about 1 KiB, RAM: block buffer of each mounted image\n"..
                "with compressed files. Without support such image is not mounted (ENOTSUP).")
--*/
#define __ROMFS_CFG_COMPRESSION__ _YES_

#endif /* _ROMFS_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
