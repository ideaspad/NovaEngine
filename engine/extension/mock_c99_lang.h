#ifndef NOVA_MOCK_C99_LANG_H
#define NOVA_MOCK_C99_LANG_H

#include "nova_extension_api.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NOVA_MOCK_LANGUAGE_NAME "c99-mock"
#define NOVA_MOCK_EXTENSION_NAME "mock"
#define NOVA_MOCK_OWNER_DOMAIN 2u
#define NOVA_MOCK_V2_OWNER_DOMAIN 3u

int32_t nova_mock_extension_entry(const NovaExtensionInitInfo* init_info);
int32_t nova_mock_v2_extension_entry(const NovaExtensionInitInfo* init_info);
void nova_mock_extension_shutdown(void);
void nova_mock_v2_extension_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* NOVA_MOCK_C99_LANG_H */
