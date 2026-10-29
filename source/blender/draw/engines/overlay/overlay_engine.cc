/* SPDX-FileCopyrightText: 2019 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw_engine
 *
 * Engine for drawing a selection map where the pixels indicate the selection indices.
 */

#include <mutex>

#include "overlay_instance.hh"

#include "overlay_engine.h"
#include "overlay_surface_provider.hh"

namespace blender::draw::overlay {

DrawEngine *Engine::create_instance()
{
  return new Instance();
}

void Engine::free_static()
{
  ShaderModule::module_free();
}

/* -------------------------------------------------------------------- */
/** \name External Surface Providers
 *
 * Registry mirrors the workbench/eevee surface-provider pattern so external engines can take
 * part in the overlay depth pre-pass. See #overlay_surface_provider.hh.
 * \{ */

static std::mutex &surface_provider_mutex()
{
  static std::mutex mutex;
  return mutex;
}

static Vector<SurfaceProvider *> &surface_providers()
{
  static Vector<SurfaceProvider *> providers;
  return providers;
}

void register_surface_provider(SurfaceProvider *provider)
{
  if (provider == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(surface_provider_mutex());
  Vector<SurfaceProvider *> &providers = surface_providers();
  if (providers.first_index_of_try(provider) == -1) {
    providers.append(provider);
  }
}

void unregister_surface_provider(SurfaceProvider *provider)
{
  if (provider == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(surface_provider_mutex());
  Vector<SurfaceProvider *> &providers = surface_providers();
  const int64_t index = providers.first_index_of_try(provider);
  if (index != -1) {
    providers.remove_and_reorder(index);
  }
}

Vector<SurfaceProvider *> surface_providers_snapshot()
{
  std::lock_guard<std::mutex> lock(surface_provider_mutex());
  return surface_providers();
}

/** \} */

}  // namespace blender::draw::overlay
