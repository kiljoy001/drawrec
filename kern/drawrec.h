/*
 * drawrec: record the screen's memory changes to a log.
 *
 * The log format is described in doc/format.md.
 */
int	drawrecon(void);
void	drawrecscreen(Memimage*);
void	drawrecpixels(Memimage*, Rectangle);
void	drawrecclient(int, int);
void	drawrecwrite(int, int, void*, long);
void	drawrecmark(char*);
void	drawrecflush(void);
void	drawrecclose(void);
