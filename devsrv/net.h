/*
 * Host socket helpers for drawsrv (implemented in net.c, plain host C).
 */
int netlisten(char*, int);
int netaccept(int);
int netrecv(int, void*, int);
int netsend(int, void*, int);
int netclose(int);
int	hostenvset(char*);	/* host environment variable set */
