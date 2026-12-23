#!/usr/bin/env bash

# configuration
Makefile_name="Makefile.in"
driver_registration_file_c="driver_registration.c"
driver_registration_file_h="driver_registration.h"
ioctl_groups_file_name="ioctl_groups.h"
ioctl_requests_file_name="ioctl_requests.h"

# variables
ioctl_groups_file_path=
ioctl_requests_file_path=
module_list=

#-------------------------------------------------------------------------------
# @brief  Check incoming arguments
# @param  arguments
# @return None
#-------------------------------------------------------------------------------
function check_args()
{
    if [ "$1" == "" ] || [ "$2" == "" ] || [ "$3" == "" ] || [ "$4" == "" ]; then
        echo "Usage: $(basename $0) <path_to_scan> <output_path> <architecture> <config-dir>"
        exit 1
    fi
}

#-------------------------------------------------------------------------------
# @brief  Gets program list in the current directory. Folder are interpreted as
#         programs. Files are ignored.
# @param  path to scan
# @return program list
#-------------------------------------------------------------------------------
function get_list()
{
    echo $(ls -F "$1" --ignore=class --ignore=~* | grep -P '/|@' | sed 's/\///g' | sed 's/@//g')
}

#-------------------------------------------------------------------------------
# @brief  Creates Makefile
# @param  None
# @return None
#-------------------------------------------------------------------------------
function create_makefile()
{
    local content='# Makefile for GNU make - file generated at build process\n\n'
    for module in $module_list; do
        content="$content-include "'$(SYS_DRV_LOC)'"/$module/Makefile\n"
    done

    echo -e $content
}

#-------------------------------------------------------------------------------
# @brief  Creates driver registration source file
# @param  None
# @return None
#-------------------------------------------------------------------------------
function create_driver_registration_file_c()
{
    local content=""
    local ifimport=""
    local modtable="const struct _module_entry _drvreg_module_table[] = {\n"
    for module in $module_list; do
        # module enabled in configuration is supported by selected CPU (otherwise the kernel
        # Makefile stops the build: enabled module without sources is reported as unsupported)
        enable="#if (__ENABLE_${module^^}__)\n"

        ifimport="$ifimport$enable"
        ifimport="$ifimport\t_IMPORT_MODULE_INTERFACE(${module^^});\n"
        ifimport="$ifimport#endif\n"

        # block device drivers define _<MODULE>_BLOCK_DEVICE in <module>_ioctl.h, value (optional): the
        # first minor number of block device, lower minor numbers are character devices
        type="S_IFCHR"
        blk_minor=0
        marker=$(grep -m1 -E "^#define[[:space:]]+_${module^^}_BLOCK_DEVICE\b" "$1/$module/${module}_ioctl.h")
        if [ -n "$marker" ]; then
            type="S_IFBLK"
            blk_minor=$(echo "$marker" | tr -d '\r' | awk '{print ($3 ~ /^[0-9]+$/) ? $3 : 0}')
        fi

        modtable="$modtable\t$enable"
        modtable="$modtable\t\t_MODULE_INTERFACE(${module^^}, $type, $blk_minor),\n"
        modtable="$modtable\t#endif\n"
    done
    modtable=$modtable"};\n"

    content=$content'// file generated automatically at build process\n\n'
    content=$content'#include "drivers/drvctrl.h"\n'
    content=$content'#include "drivers/driver.h"\n'
    content=$content'#include "lib/misc.h"\n'
    content=$content'#include "config.h"\n\n'
    content=$content$ifimport
    content=$content$modtable

    echo -e $content
}

#-------------------------------------------------------------------------------
# @brief  Creates driver registration header file
# @param  None
# @return None
#-------------------------------------------------------------------------------
function create_driver_registration_file_h()
{
    local content=""
    local modenum="enum _MODID {\n"

    for module in $module_list; do
        enable="#if (__ENABLE_${module^^}__)\n"

        modenum="$modenum\t$enable"
        modenum="$modenum\t_MODID_${module^^},\n"
        modenum="$modenum\t#endif\n"
    done
    modenum=$modenum"\t_drvreg_number_of_modules\n};\n"

    content=$content'// file generated automatically at build process\n\n'
    content=$content'#include "config.h"\n\n'
    content=$content$modenum

    echo -e $content
}

#-------------------------------------------------------------------------------
# @brief  Creates module enumerator file
# @param  None
# @return None
#-------------------------------------------------------------------------------
function create_ioctl_groups_file()
{
    enum="// file generated automatically at build process\n"
    enum=$enum"enum _IO_GROUP {\n"
    enum=$enum"\t_IO_GROUP_PIPE,\n"
    enum=$enum"\t_IO_GROUP_STORAGE,\n"
    enum=$enum"\t_IO_GROUP_VFS,\n"
    enum=$enum"\t_IO_GROUP_DEVICE,\n"
    for module in $module_list; do enum=$enum"\t_IO_GROUP_${module^^},\n"; done
    enum=$enum"};"

    echo -e $enum

    # prevents compilation of all related objects at every build
    /bin/touch --reference=./Makefile "$ioctl_groups_file_path"
}

#-------------------------------------------------------------------------------
# @brief  Creates module enumerator file
# @param  None
# @return None
#-------------------------------------------------------------------------------
function create_ioctl_requests_file()
{
    content="// file generated automatically at build process\n"
    for module in $module_list; do
        content="$content#include \""$module"_ioctl.h\"\n"
    done

    echo -ne $content

    # prevents compilation of all related objects at every build
    /bin/touch --reference=./Makefile "$ioctl_requests_file_path"
}

#-------------------------------------------------------------------------------
# @brief  Creates ioctl requests for application purpose.
# @param  path_to_scan
# @param  output_path
# @param  architecture
# @return None
#-------------------------------------------------------------------------------
function create_ioctl_application_requests_file()
{
    mkdir -p $2/../ioctl
    mkdir -p $2/../ioctl/drivers

    echo "" > "$2/../ioctl/$ioctl_requests_file_name"

    for module in $module_list; do
        cp $1/$module/${module}_ioctl.h $2/../ioctl/${module}_ioctl.h
        echo "#include \"${module}_ioctl.h\"" >> "$2/../ioctl/$ioctl_requests_file_name"
    done

    echo "#include \"gpio_defs.h\"" >> "$2/../ioctl/$ioctl_requests_file_name"

    cp src/include/drivers/ioctl_macros.h "$2/../ioctl/drivers/ioctl_macros.h"
    cp -r src/include/drivers/class "$2/../ioctl/drivers/"
    cp $4/arch/$3/gpio_flags.h "$2/../ioctl/gpio_defs.h"
}

#-------------------------------------------------------------------------------
# @brief  Script main function
# @param  path to scan drivers
# @param  output path
#-------------------------------------------------------------------------------
function main()
{
    check_args "$1" "$2" "$3" "$4"

    ioctl_groups_file_path="$2/$ioctl_groups_file_name"
    ioctl_requests_file_path="$2/$ioctl_requests_file_name"
    module_list=$(get_list "$1")

    create_makefile > "$2/$Makefile_name"
    create_driver_registration_file_c $1 > "$2/$driver_registration_file_c"
    create_driver_registration_file_h $1 > "$2/$driver_registration_file_h"
    create_ioctl_groups_file > "$ioctl_groups_file_path"
    create_ioctl_requests_file $1 > "$ioctl_requests_file_path"
    create_ioctl_application_requests_file $1 $2 $3 $4
}

main "$1" "$2" "$3" "$4"
