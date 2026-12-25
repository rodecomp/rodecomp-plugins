#pragma once

#include "RoPlugin.h"

// Hooks EffectLists::RegisterAllocators to add the costume aura effects 1325-1346 (CostumeAuras.cpp).
bool InstallCostumeAuras(const RoHostApi* host);

// Takes the effects out of the running game's list again, with every aura they are drawing.
void RemoveCostumeAuras();
