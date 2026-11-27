/*
 * gui-null: headless screen, in-memory only.
 *
 * nullflushes counts calls to flushmemscreen so a replay program
 * can tell when the client has finished a frame.
 * nullshot writes the current screen as a binary PPM (P6).
 * The control FIFO's "sync" command flushes the recorder and writes
 * "sync FLUSHES BYTES" to DRAWNULL_CTL.sync (atomically, via .tmp).
 */
extern ulong nullflushes;
int nullppm(int);
int nullppmsize(int, int, int);
int nullshot(char*);
