/* The clock BittyHTTP asks its host for, in seconds (MIT, as upstream). */
#include "WebServer.h"

t_ElapsedTime ReadElapsedClock(void)
{
	return (t_ElapsedTime)time(NULL);
}
