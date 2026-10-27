/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup creator
 *
 * Android-specific creator entry point, used when Blender runs inside an APK.
 *
 * Blender is built as a shared library (libblender.so) which SDLActivity loads at startup,
 * calling the main entry point defined below.
 *
 * NOTE: With the native GHOST Android backend (without `WITH_GHOST_SDL`), GameActivity loads it
 * instead and its native app glue calls `android_main()` on a dedicated thread,
 * which calls the same main entry point.
 */

#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include <android/log.h>
#include <unistd.h>

#ifdef WITH_GHOST_SDL
#  include <SDL3/SDL_main.h>
#else
#  include <string>
#  include <vector>

#  include <game-activity/native_app_glue/android_native_app_glue.h>
#  include <jni.h>

#  include "GHOST_Android.hh"
#endif

#include "creator_intern.h"

#define BLENDER_LOG_TAG "blender"

/* -------------------------------------------------------------------- */
/** \name Standard Output Redirection to the System Log
 * \{ */

static void stdio_logcat_pump_fn(int read_fd)
{
  char buffer[1024];
  ssize_t size;

  while ((size = read(read_fd, buffer, sizeof(buffer) - 1)) > 0) {
    buffer[size] = '\0';
    __android_log_write(ANDROID_LOG_INFO, BLENDER_LOG_TAG, buffer);
  }

  close(read_fd);
}

static bool redirect_stdio_to_logcat()
{
  int fds[2];
  if (pipe(fds) == -1) {
    return false;
  }

  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  dup2(fds[1], STDOUT_FILENO);
  dup2(fds[1], STDERR_FILENO);
  close(fds[1]);

  std::thread(stdio_logcat_pump_fn, fds[0]).detach();
  return true;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Entry Point
 * \{ */

/* Renamed to SDL_main by <SDL3/SDL_main.h>, called by SDLActivity. */
int main(int argc, char *argv[])
{
  if (!redirect_stdio_to_logcat()) {
    __android_log_write(ANDROID_LOG_WARN,
                        BLENDER_LOG_TAG,
                        "creator: Failed to redirect stdio to Android system log.");
  }

  /* Root of the extracted install tree, set by BlenderActivity. */
  const char *extract_dir = getenv("BLENDER_ANDROID_EXTRACT_DIR");
  if (extract_dir == nullptr) {
    printf("creator: BLENDER_ANDROID_EXTRACT_DIR is not set.\n");
    return EXIT_FAILURE;
  }

  /* Override argv[0] (the theorical program name) with a fake <install>/blender for
   * appdir.cc to be able to infer the program_dirname and find the extracted install. */
  const std::string argv0 = std::string(extract_dir) + "/blender";
  argv[0] = const_cast<char *>(argv0.c_str());

  printf("creator: entering Blender main().\n");

  return creator_main(argc, const_cast<const char **>(argv));
}

/** \} */

#ifndef WITH_GHOST_SDL

/* -------------------------------------------------------------------- */
/** \name GameActivity Entry Point
 * \{ */

static std::vector<std::string> activity_arguments(android_app *app)
{
  std::vector<std::string> arguments;

  JavaVM *vm = app->activity->vm;
  JNIEnv *env = nullptr;
  if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
    return arguments;
  }

  jobject activity = app->activity->javaGameActivity;
  jclass activity_class = env->GetObjectClass(activity);
  jmethodID get_arguments = env->GetMethodID(
      activity_class, "getArguments", "()[Ljava/lang/String;");
  if (get_arguments) {
    jobjectArray array = static_cast<jobjectArray>(env->CallObjectMethod(activity, get_arguments));
    if (array) {
      const jsize length = env->GetArrayLength(array);
      for (jsize i = 0; i < length; i++) {
        jstring item = static_cast<jstring>(env->GetObjectArrayElement(array, i));
        const char *utf8 = env->GetStringUTFChars(item, nullptr);
        arguments.emplace_back(utf8);
        env->ReleaseStringUTFChars(item, utf8);
        env->DeleteLocalRef(item);
      }
      env->DeleteLocalRef(array);
    }
  }
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  env->DeleteLocalRef(activity_class);

  /* Blender's main thread keeps the attachment, GHOST uses JNI from it. */
  return arguments;
}

/* Called by GameActivity's native app glue, on its own thread. */
void android_main(android_app *app)
{
  GHOST_AndroidSetApp(app);

  std::vector<std::string> arguments = activity_arguments(app);
  std::vector<char *> argv;
  std::string program = "blender";
  argv.push_back(program.data());
  for (std::string &argument : arguments) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);

  main(int(argv.size()) - 1, argv.data());

  /* Blender usually exits the process directly, only returning on early failures. */
  GameActivity_finish(app->activity);
  app->activity->vm->DetachCurrentThread();
}

/** \} */

#endif /* !WITH_GHOST_SDL */
