/*
 * port/halo2/h2_game_calls.h: HaloPad Apple replacement for upstream
 * port/macos/sound/game_calls.h. Uses dynamic h2_guest_base and synthetic
 * host callback IDs (0x1e000000+) instead of Mach-O binary mirroring (mirror()).
 */
#ifndef PORT_MACOS_SOUND_GAME_CALLS_H
#define PORT_MACOS_SOUND_GAME_CALLS_H
#include <stdint.h>

extern uint64_t h2_guest_base;
extern uint32_t h2_register_host_callback(void *fn);

/* Override upstream port/platform/game_address.h so PORT_LOAD uses dynamic h2_guest_base
   instead of the hardcoded 1 TiB GUEST_BIAS (0x10000000000ULL). */
#ifndef PORT_GAME_ADDRESS_H
#define PORT_GAME_ADDRESS_H
#define PORT_ADDRESS(type) unsigned int
#define PORT_STORE(pointer) ((unsigned int)(__UINTPTR_TYPE__)(pointer))
static inline __UINTPTR_TYPE__ port_address_load(unsigned int address)
{
	return address < 0x10000u ? address : (h2_guest_base | address);
}
#define PORT_LOAD(type, address) ((type)port_address_load((unsigned int)(__UINTPTR_TYPE__)(address)))
typedef PORT_ADDRESS(unsigned char *) port_game_address;
#endif

#define PORT_MAC_OBJECT(p) \
    ((__typeof__(p))((uintptr_t)(p) - 1 < 0xffffffffu ? h2_guest_base | (uintptr_t)(p) : (uintptr_t)(p)))

/* Matches port/sound/state.h's `#define PORT_CALL_SLOT(name) name##_slot`.
 * Registers the host trampoline in _h2_host_callbacks during deferred h2_ctors init. */
#define PORT_MAC_SLOT(result, name, parameters, arguments) \
    static result METHOD name##_impl parameters { return name arguments; } \
    static void *name##_slot; \
    __attribute__((constructor)) static void name##_h2_reg(void) { \
        name##_slot = (void *)(uintptr_t)h2_register_host_callback((void *)name##_impl); \
    }

#endif
