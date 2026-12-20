// Vibrations : le PC transmet les moteurs de la manette Xbox virtuelle que Cemu fait vibrer.
#pragma once
#include <switch.h>

void	rumble_init(void);
// Nouvelles valeurs des moteurs (0-255), depuis le fil reseau.
void	rumble_set(u8 large, u8 small);
// Applique les vibrations aux manettes actuellement utilisees (boucle principale).
void	rumble_update(u32 style_set, bool enabled, u64 now_ns);
void	rumble_stop(void);
