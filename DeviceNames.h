/* ============================================================================
 * DeviceNames.h  -  user labels for the tanks and DC sources on this boat
 *
 * "SA 46 / DC 0" is precise and unambiguous, which is exactly what you want
 * when two devices collide on instance 0 - and useless when you are trying to
 * decide whether to run the watermaker. This lets the boat's own vocabulary sit
 * on top: "House", "Start", "Thruster", "Port Fuel".
 *
 * KEYED THE SAME WAY THE DATA IS
 * ------------------------------
 * A label is attached to (kind, source address, instance), the same identity
 * the readings use (see N2kState.h). Naming by instance alone would put one
 * label on two different banks in exactly the collision case that motivated
 * this. The consequence is the same one the data has: if a device re-claims a
 * different source address, its label goes with the old address and the device
 * shows unnamed again. That is visible and fixable in a way that a silently
 * mislabelled battery is not.
 *
 * The table is small, fixed and pure - the .ino owns persistence, like every
 * other setting here - so the lookup is host-testable.
 * ============================================================================ */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define DEV_NAME_MAX   28      // fits a pre-filled model ID like
                               // "Orion XS 12/12-50a Charger", plus a NUL
#define DEV_NAMES_MAX  16      // more than any boat this display suits

enum DevKind : uint8_t { DEV_BATTERY = 0, DEV_TANK };

struct DevName {
  bool    used     = false;
  uint8_t kind     = DEV_BATTERY;
  uint8_t source   = 255;
  uint8_t instance = 0;
  bool    hidden   = false;    // suppressed from the tabs AND from alarms
  char    name[DEV_NAME_MAX] = { 0 };
};

inline DevName g_devNames[DEV_NAMES_MAX];

inline int devNameFind(uint8_t kind, uint8_t source, uint8_t instance) {
  for (int i = 0; i < DEV_NAMES_MAX; i++)
    if (g_devNames[i].used && g_devNames[i].kind == kind &&
        g_devNames[i].source == source && g_devNames[i].instance == instance)
      return i;
  return -1;
}

// The label, or nullptr when this device has not been named. Callers fall back
// to the source/instance identity rather than inventing something.
inline const char* devNameGet(uint8_t kind, uint8_t source, uint8_t instance) {
  int i = devNameFind(kind, source, instance);
  return (i >= 0 && g_devNames[i].name[0]) ? g_devNames[i].name : nullptr;
}

// Is this device suppressed? A hidden device is not drawn AND takes no part in
// alarms — see the note in Alarms.h. Anything unknown is visible, so a device
// that appears for the first time is never silently ignored.
inline bool devHidden(uint8_t kind, uint8_t source, uint8_t instance) {
  int i = devNameFind(kind, source, instance);
  return i >= 0 && g_devNames[i].hidden;
}

// Set the name, the hidden flag, or both. An entry is dropped only when it
// carries neither — clearing the name of a HIDDEN device must not un-hide it,
// which an "empty name means delete" rule would do.
inline bool devEntrySet(uint8_t kind, uint8_t source, uint8_t instance,
                        const char* name, bool hidden) {
  int i = devNameFind(kind, source, instance);
  bool empty = (!name || !name[0]);

  if (empty && !hidden) {
    if (i >= 0) g_devNames[i] = DevName();
    return true;
  }
  if (i < 0) {
    for (int k = 0; k < DEV_NAMES_MAX && i < 0; k++) if (!g_devNames[k].used) i = k;
    if (i < 0) return false;                     // table full
    g_devNames[i].used = true;
    g_devNames[i].kind = kind;
    g_devNames[i].source = source;
    g_devNames[i].instance = instance;
  }
  g_devNames[i].hidden = hidden;
  snprintf(g_devNames[i].name, DEV_NAME_MAX, "%s", empty ? "" : name);
  return true;
}

// Name-only convenience: preserves whatever hidden state the entry already had.
inline bool devNameSet(uint8_t kind, uint8_t source, uint8_t instance, const char* name) {
  int i = devNameFind(kind, source, instance);
  bool wasHidden = (i >= 0) && g_devNames[i].hidden;
  bool empty = (!name || !name[0]);

  if (empty && !wasHidden) {
    if (i >= 0) g_devNames[i] = DevName();
    return true;
  }
  if (i < 0) {
    for (int k = 0; k < DEV_NAMES_MAX && i < 0; k++) if (!g_devNames[k].used) i = k;
    if (i < 0) return false;                     // table full
    g_devNames[i].used = true;
    g_devNames[i].kind = kind;
    g_devNames[i].source = source;
    g_devNames[i].instance = instance;
  }
  g_devNames[i].hidden = wasHidden;
  snprintf(g_devNames[i].name, DEV_NAME_MAX, "%s", empty ? "" : name);
  return true;
}

inline void devSetHidden(uint8_t kind, uint8_t source, uint8_t instance, bool hidden) {
  int i = devNameFind(kind, source, instance);
  const char* nm = (i >= 0) ? g_devNames[i].name : "";
  devEntrySet(kind, source, instance, nm, hidden);
}

// What to show for a device: its label if it has one, else the identity that
// uniquely describes it.
inline void devNameLabel(uint8_t kind, uint8_t source, uint8_t instance,
                         char* out, size_t n) {
  const char* nm = devNameGet(kind, source, instance);
  if (nm) snprintf(out, n, "%s", nm);
  else if (kind == DEV_BATTERY) snprintf(out, n, "SA %u/DC %u",
                                         (unsigned)source, (unsigned)instance);
  else snprintf(out, n, "SA %u/#%u", (unsigned)source, (unsigned)instance);
}

// Which entries are worth persisting: named, hidden, or both.
inline bool devNamePersistable(const DevName& d) {
  return d.used && (d.name[0] || d.hidden);
}

// Pack the identity of every persistable entry into (kind, source, instance)
// triples, and return how many were written. `cap` is the size of `out` in
// BYTES; it needs DEV_NAMES_MAX * 3.
//
// This exists because Preferences cannot enumerate its own keys. The first
// version of the loader coped by GUESSING which keys existed - both kinds,
// every source, instances 0..7 - which silently dropped every device whose
// instance was 8 or above. SA 225/DC 239 and SA 5/DC 50 saved correctly and
// were then never looked for again, while DC 0..7 survived and made the bug
// look intermittent. Storing the identities alongside the names turns loading
// back into a read of what is actually there.
inline int devNamesIndex(uint8_t* out, size_t cap) {
  int n = 0;
  for (int i = 0; i < DEV_NAMES_MAX; i++) {
    const DevName& d = g_devNames[i];
    if (!devNamePersistable(d)) continue;
    if ((size_t)(n * 3 + 3) > cap) break;
    out[n * 3 + 0] = d.kind;
    out[n * 3 + 1] = d.source;
    out[n * 3 + 2] = d.instance;
    n++;
  }
  return n;
}

// NVS key for one entry: kind letter, source, instance. Short enough for the
// 15-character limit Preferences imposes on keys.
inline void devNameKey(uint8_t kind, uint8_t source, uint8_t instance,
                       char* out, size_t n) {
  snprintf(out, n, "%c%u_%u", kind == DEV_BATTERY ? 'b' : 't',
           (unsigned)source, (unsigned)instance);
}
