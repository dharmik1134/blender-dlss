/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_material.hh"

#include "BKE_lib_id.hh"
#include "DNA_material_types.h"

namespace blender::io::fbx {

ufbxw_material export_material(ufbxw_scene *fscene, const Material *mat)
{
  //@TODO: very bare-bones materials for now
  ufbxw_material fmat = ufbxw_create_material(fscene, UFBXW_MATERIAL_FBX_LAMBERT);
  ufbxw_set_name(fscene, fmat.id, mat ? BKE_id_name(mat->id) : "<null material>");
  if (mat) {
    ufbxw_set_vec3(fscene, fmat.id, "DiffuseColor", {mat->r, mat->g, mat->b});
  }
  return fmat;
}

}  // namespace blender::io::fbx
