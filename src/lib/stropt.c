/*==============================================================================
File     stropt.c

Author   Daniel Zorychta

Brief    String options analyze library.

         Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

         This program is free software; you can redistribute it and/or modify
         it under the terms of the GNU General Public License version 2 as
         published by the Free Software Foundation.

         The dnx RTOS is distributed in the hope that it will be useful,
         but WITHOUT ANY WARRANTY; without even the implied warranty of
         MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
         GNU General Public License for more details.

         Programs using the kernel by system calls are not covered by the license,
         drivers and file systems of drvset partition: exception, see the license
         file: LICENSES/LicenseRef-dnx-RTOS.txt.


==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "lib/stropt.h"
#include "lib/strlcat.h"
#include "lib/strlcpy.h"
#include "lib/conv.h"
#include "lib/ctype.h"
#include "lib/cast.h"
#include "lib/misc.h"

/*==============================================================================
  Local macros
==============================================================================*/

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  External objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function checks if key starts at given position (beginning of
 *         options or after comma or space).
 *
 * @param  opts         option line
 * @param  pos          position in option line
 *
 * @return True if key starts at position.
 */
//==============================================================================
static bool is_key_start(const char *opts, const char *pos)
{
        return (pos == opts) || (*(pos - 1) == ',') || isspace(*(pos - 1));
}

//==============================================================================
/**
 * @brief  Function try find selected variable in opts.
 *
 * @param  opts         option line
 * @param  var          finding variable
 * @param  len          found value length
 *
 * @return Pointer to found value.
 */
//==============================================================================
static const char *find_var(const char *opts, const char *var, size_t *len)
{
        char token[32];
        _strlcpy(token, var, sizeof(token));
        _strlcat(token, "=", sizeof(token));

        for (const char *o = opts; (o = strstr(o, token)); o++) {
                if (is_key_start(opts, o)) {
                        const char *val = o + strlen(token);
                        const char *end = strchr(val, ',');
                        *len = end ? cast(size_t, end - val) : strlen(val);
                        return val;
                }
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Function try find selected flag (key without value).
 *
 * @param  opts         option line
 * @param  flag         finding flag
 *
 * @return If flag found true is returned, false otherwise.
 */
//==============================================================================
static bool find_flag(const char *opts, const char *flag)
{
        size_t len = strlen(flag);
        if (len == 0) {
                return false;
        }

        for (const char *o = opts; (o = strstr(o, flag)); o++) {
                char e = o[len];
                if (is_key_start(opts, o) && ((e == ',') || (e == '\0') || isspace(e))) {
                        return true;
                }
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function return integer value from given configuration.
 *
 * Function found expression: VAR=VAL.
 *
 * @param opts          options to analyse
 * @param var           variable to search
 * @param default       value used if variable does not found
 *
 * @return Integer (on error or when variable does not found the default value).
 */
//==============================================================================
int _stropt_get_int(const char *opts, const char *var, int defval)
{
        int retval = defval;

        if (opts && var) {

                size_t len = 0;
                const char *val = find_var(opts, var, &len);

                if (val && len) {
                        int32_t value = defval;
                        sys_strtoi32(val, 0, &value);
                        retval = value;
                }
        }

        return retval;
}

//==============================================================================
/**
 * @brief  Function return integer value from given configuration.
 *
 * Function found expression: VAR=STR.
 *
 * @param opts          options to analyze
 * @param var           variable to search
 * @param len           string length
 *
 * @return On success string pointer and length passed by len pointer, otherwise NULL.
 */
//==============================================================================
const char *_stropt_get_string_ref(const char *opts, const char *var, size_t *len)
{
        const char *str = NULL;

        if (opts && var && len) {
                str = find_var(opts, var, len);
        }

        return str;
}

//==============================================================================
/**
 * @brief  Function copy string from option.
 *
 * Function found expression: VAR=STR.
 *
 * @param opts          options to analyze
 * @param var           variable to search
 * @param buf           destination buffer
 * @param buflen        destination buffer length
 *
 * @return On success string pointer and length passed by len pointer, otherwise NULL.
 */
//==============================================================================
size_t _stropt_get_string_copy(const char *opts, const char *var, char *buf, size_t buflen)
{
        size_t copied = 0;

        if (opts && var && buf && buflen) {
                size_t len = 0;
                const char *str = find_var(opts, var, &len);

                if (str && len) {
                        copied = len + 1 < buflen ? len + 1 : buflen;
                        _strlcpy(buf, str, copied);
                }
        }

        return copied;
}

//==============================================================================
/**
 * @brief  Function return boolean value from given configuration.
 *
 * Function found expression: VAR=BOOL (1, yes, on, true, enable, set or 0, no,
 * off, false, disable, reset) or VAR without value (flag: true).
 *
 * @param opts          options to analyse
 * @param var           variable to search
 * @param defval        value used if variable does not found or value is not correct
 *
 * @return 1, 0 or defval.
 */
//==============================================================================
int _stropt_get_bool(const char *opts, const char *var, int defval)
{
        static const char *const VALUES[] = {"0", "no", "off", "false", "disable", "reset",
                                             "1", "yes", "on", "true", "enable", "set"};

        if (!opts || !var) {
                return defval;
        }

        size_t len = 0;
        const char *val = find_var(opts, var, &len);
        if (!val) {
                return find_flag(opts, var) ? 1 : defval;
        }

        /* value is terminated by comma, space or end of string */
        for (size_t i = 0; i < len; i++) {
                if (isspace(val[i])) {
                        len = i;
                        break;
                }
        }

        for (size_t i = 0; i < ARRAY_SIZE(VALUES); i++) {
                if ((strlen(VALUES[i]) == len) && (strncmp(val, VALUES[i], len) == 0)) {
                        return (i < (ARRAY_SIZE(VALUES) / 2)) ? 0 : 1;
                }
        }

        return defval;
}

//==============================================================================
/**
 * @brief  Function check if flag exist.
 *
 * @param opts          options to analyse
 * @param flag          flag to find
 *
 * @return On success return true, otherwise false.
 */
//==============================================================================
bool _stropt_is_flag(const char *opts, const char *flag)
{
        if (opts && flag) {
                return find_flag(opts, flag);
        } else {
                return false;
        }
}

//==============================================================================
/**
 * @brief  Function return enumeration value from given configuration.
 *
 * Function found expression: VAR=NAME or VAR=NUMBER. NAME is searched in the
 * names table (index of found name is returned), NUMBER is returned directly
 * (only if names are not numbers, e.g. "1", "4", "8").
 *
 * @param opts          options to analyze
 * @param var           variable to search
 * @param names         names of enumeration values (index is value, NULL entries are skipped)
 * @param count         number of names
 * @param defval        value used if variable does not found
 *
 * @return Enumeration value, <i>defval</i> if variable does not exist, -1 if
 *         value is not correct (unknown name or number out of range).
 */
//==============================================================================
int _stropt_get_enum(const char *opts, const char *var, const char *const names[], size_t count, int defval)
{
        if (!opts || !var) {
                return defval;
        }

        size_t len = 0;
        const char *val = find_var(opts, var, &len);
        if (!val) {
                return defval;
        }

        /* value is terminated by comma, space or end of string */
        for (size_t i = 0; i < len; i++) {
                if (isspace(val[i])) {
                        len = i;
                        break;
                }
        }

        if (len == 0) {
                return -1;
        }

        for (size_t i = 0; i < count; i++) {
                if (names[i] && (strlen(names[i]) == len) && (strncmp(val, names[i], len) == 0)) {
                        return (int)i;
                }
        }

        /* number is index of value, not accepted if names are numbers */
        bool numeric_names = false;
        for (size_t i = 0; i < count; i++) {
                if (names[i] && isdigit(names[i][0])) {
                        numeric_names = true;
                        break;
                }
        }

        if (isdigit(val[0]) && !numeric_names) {
                i32_t value = -1;
                const char *end = sys_strtoi32(val, 0, &value);
                if ((end == val + len) && (value >= 0) && ((size_t)value < count)) {
                        return value;
                }
        }

        return -1;
}

/*==============================================================================
  End of file
==============================================================================*/
