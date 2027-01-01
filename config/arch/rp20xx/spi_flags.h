/*==============================================================================
@file    spi_flags.h

@author  Daniel Zorychta

@brief   SPI module configuration flags.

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

#ifndef _SPI_FLAGS_H_
#define _SPI_FLAGS_H_

/*--
this:SetTitle("Home > Microcontroller > SPI", "The SPI module configuration.")
++*/

/*--
this:AddWidget("Combobox", "Default Clock divider")
this:AddItem("clk_peri / 2", "SPI_CLK_DIV__2")
this:AddItem("clk_peri / 4", "SPI_CLK_DIV__4")
this:AddItem("clk_peri / 8", "SPI_CLK_DIV__8")
this:AddItem("clk_peri / 16", "SPI_CLK_DIV__16")
this:AddItem("clk_peri / 32", "SPI_CLK_DIV__32")
this:AddItem("clk_peri / 64", "SPI_CLK_DIV__64")
this:AddItem("clk_peri / 128", "SPI_CLK_DIV__128")
this:AddItem("clk_peri / 256", "SPI_CLK_DIV__256")
--*/
#define __SPI_DEFAULT_CLK_DIV__ SPI_CLK_DIV__4

/*--
this:AddWidget("Combobox", "Default SPI mode")
this:AddItem("Mode 0: SCK Low at idle, capture on rising edge", "SPI_MODE__0")
this:AddItem("Mode 1: SCK Low at idle, capture on falling edge", "SPI_MODE__1")
this:AddItem("Mode 2: SCK High at idle, capture on falling edge", "SPI_MODE__2")
this:AddItem("Mode 3: SCK High at idle, capture on rising edge", "SPI_MODE__3")
--*/
#define __SPI_DEFAULT_MODE__ SPI_MODE__0

/*--
this:AddWidget("Combobox", "Default Bit order")
this:AddItem("LSb first", "_NO_")
this:AddItem("MSb first", "_YES_")
--*/
#define __SPI_DEFAULT_MSB_FIRST__ _YES_

#endif /* _SPI_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
