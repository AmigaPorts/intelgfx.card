/* SPDX-License-Identifier: MIT */
#include "dev/intel_device_info_serialize.h"

int main(int argc, char **argv)
{
    struct intel_device_info device;
    if (argc != 2 || !intel_get_device_info_from_pci_id(strtol(argv[1], NULL, 0), &device))
        return 2;

    JSON_Value *json = intel_device_info_dump_json(&device);
    char *text = json_serialize_to_string(json);
    if (!text)
        return 3;
    puts(text);
    json_free_serialized_string(text);
    json_value_free(json);
    return 0;
}
