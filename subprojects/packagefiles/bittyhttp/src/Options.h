/*******************************************************************************
 * FILENAME: Options.h
 *
 * PROJECT:
 *    Bitty HTTP
 *
 * FILE DESCRIPTION:
 *    cGTP's settings for the server, replacing the file of the same name in
 *    the BittyHTTP sources: a prompt can be long, so the argument memory and
 *    header lines are larger than the microcontroller defaults.
 *
 * COPYRIGHT:
 *    Copyright (c) 2019 Paul Hutchinson (MIT license, see upstream LICENSE)
 *
 *******************************************************************************/
#ifndef __OPTIONS_H_
#define __OPTIONS_H_

#define DOCVER                              "1.0.0.0"
#define WS_OPT_MAX_CONNECTIONS              8
#define WS_OPT_ARG_MEMORY_SIZE              65536
#define WS_SECONDS_UNTIL_CONNECTION_RELEASE 10
#define WS_LINE_BUFFER_SIZE                 4096
#define WS_POST_BOUNDARY_SIZE               70

#endif
