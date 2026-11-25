/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <cstdio>
#include <cstdlib>
#include <string>

#include <unistd.h>

#define SDL_MAIN_HANDLED
//#define SDL_USE_MAIN_CALLBACKS
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "creator_intern.h"

/* -------------------------------------------------------------------- */
/** \name Entry Point
 * \{ */

/* Renamed to SDL_main by <SDL3/SDL_main.h>, called by SDLActivity. */
int main(int argc, char *argv[])
{
  const char *extract_dir = "/data/local/tmp";

  /* Override argv[0] (the theorical program name) with a fake <install>/blender for
   * appdir.cc to be able to infer the program_dirname and find the extracted install. */
  const std::string argv0 = std::string(extract_dir) + "/blender";
  argv[0] = const_cast<char *>(argv0.c_str());

  printf("creator: entering Blender main().\n");

  // Hacky workaround until we can use SDL_Main properly
  SDL_SetMainReady();
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
    printf("SDL_Init failed: %s\n", SDL_GetError());
    return -1;
  }

  return creator_main(argc, const_cast<const char **>(argv));
}

/** \} */
