/* SPDX-FileCopyrightText: 2011-2022 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

namespace blender {
struct RenderEngine;
struct Scene;
struct UserDef;
}  // namespace blender

#include "device/device.h"

CCL_NAMESPACE_BEGIN

/* Get number of threads to use for rendering. */
int blender_device_threads(blender::Scene &b_scene);

/* True when "Force Final Render Device" applies: a final still or animation render, not the
 * viewport, a material preview or a bake. */
bool blender_use_force_final_device(const blender::RenderEngine &b_engine,
                                    const blender::Scene &b_scene,
                                    bool background);

/* Convert Blender settings to device specification. In addition, preferences_device contains the
 * device chosen in Cycles global preferences, which is useful for the denoiser device selection.
 */
DeviceInfo blender_device_info(blender::UserDef &b_preferences,
                               blender::Scene &b_scene,
                               bool background,
                               bool preview,
                               bool use_force_final_device,
                               DeviceInfo &preferences_device);

CCL_NAMESPACE_END
