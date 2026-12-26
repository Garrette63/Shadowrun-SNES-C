#ifndef SNESRECOMP_SAVESTATE_H
#define SNESRECOMP_SAVESTATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SNESRECOMP_SAVESTATE_SLOTS 10
#define SNESRECOMP_QUICKSAVE_SLOTS 3
#define SNESRECOMP_QUICKSAVE_SLOT_BASE SNESRECOMP_SAVESTATE_SLOTS
#define SNESRECOMP_TOTAL_SAVESTATE_SLOTS \
    (SNESRECOMP_SAVESTATE_SLOTS + SNESRECOMP_QUICKSAVE_SLOTS)
/* Headless/scripted save directory is the portable local "savestates" folder.
 * Live play stores saves only in a "saves" folder inside the game directory
 * returned by platform_game_dir() and does not read or migrate saves from any
 * other location. */
#define SNESRECOMP_SAVESTATE_DIR "savestates"
#define SNESRECOMP_SAVESTATE_LOCAL_DIR "saves"
#define SNESRECOMP_SAVESTATE_BACKUP_SUBDIR "backups"

/* Save slot IDs 0..9 are the ten free slots (slot_01..10). IDs 10..12 are the
 * three cycling quick-save slots (quick_01..03). Paths for a slot:
 *   <save_dir>/slot_NN.state      full save state (native + hardware state)
 *   <save_dir>/slot_NN.png        screenshot of the saved game screen
 *   <save_dir>/slot_NN_thumb.bmp  thumbnail used by the launcher menu
 * Quick slots use the same layout under quick_NN.*. Any output buffer may be
 * NULL. Live play stores saves only in <game_dir>/saves/; headless/scripted
 * runs keep the local savestates/ path. The previous copy of each slot is
 * kept in <save_dir>/backups/. */
const char *snesrecomp_savestate_dir(void);
void snesrecomp_savestate_slot_paths(int slot,
                                     char *state_path, size_t state_size,
                                     char *image_path, size_t image_size,
                                     char *thumb_path, size_t thumb_size);
void snesrecomp_savestate_backup_paths(int slot,
                                       char *state_path, size_t state_size,
                                       char *image_path, size_t image_size,
                                       char *thumb_path, size_t thumb_size);
bool snesrecomp_savestate_ensure_dir(void);
bool snesrecomp_savestate_slot_exists(int slot);
void snesrecomp_savestate_slot_label(int slot, char *out, size_t out_size);
void snesrecomp_savestate_slot_name(int slot, char *out, size_t out_size);
/* Quick-save rotation metadata: quick index is 0..2. latest returns -1 when
 * there is no quick save (or no valid metadata and no slot files). */
int  snesrecomp_savestate_quick_latest(void);
int  snesrecomp_savestate_quick_next_slot(void);
void snesrecomp_savestate_quick_mark_latest(int quick_index);

/* Slot ID of the most recently written save across all slots (free slots
 * 0..9 and quick slots 10..12, by state-file modification time, falling back
 * to the backup state when the primary is missing), or -1 when no save
 * exists. Used by the startup launcher's Continue entry. */
int  snesrecomp_savestate_most_recent(void);
uint64_t snesrecomp_savestate_build_id(void);

#endif /* SNESRECOMP_SAVESTATE_H */
