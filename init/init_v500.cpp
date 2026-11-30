// SPDX-License-Identifier: Apache-2.0
#include <android-base/logging.h>
#include <android-base/properties.h>
#define _REALLY_INCLUDE_SYS__SYSTEM_PROPERTIES_H_
#include <sys/_system_properties.h>

void vendor_load_properties() {
    // Keep the original bootloader mode in ro.boot.mode for diagnosis.
    if (android::base::GetProperty("ro.bootmode", "") != "chargerlogo") return;

    constexpr char mode[] = "charger";
    auto* prop = const_cast<prop_info*>(__system_property_find("ro.bootmode"));
    if (!prop || __system_property_update(prop, mode, sizeof(mode) - 1) != 0) {
        LOG(ERROR) << "V500: could not select charger boot for LG chargerlogo";
    }
}
