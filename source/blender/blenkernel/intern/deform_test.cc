/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_deform.hh"
#include "BKE_global.hh"
#include "BKE_gtest_base.hh"
#include "BKE_main.hh"
#include "BKE_mesh.hh"
#include "BKE_modifier.hh"
#include "BKE_object.hh"
#include "BKE_object_deform.h"

#include "BLI_listbase.hh"
#include "MEM_guardedalloc.h"

#include "DNA_ID.h"
#include "DNA_mesh_types.h"
#include "DNA_meshdata_types.h"
#include "DNA_modifier_types.h"
#include "DNA_object_types.h"

#include "testing/testing.h"

namespace blender::bke::tests {

class DeformWeightsNormalizeTest : public BlenderGTestBase {};

TEST_F(DeformWeightsNormalizeTest, EmptyWeights)
{
  /* Just making sure we don't crash on a vertex with no weights. */

  /* Some compilers don't like zero-length arrays, so we just do nullptr here as
   * a stand-in. */
  MDeformWeight *weights = nullptr;

  MDeformVert vert = {weights, 0, 0};

  BKE_defvert_normalize_ex(vert, {}, {}, {});
}

TEST_F(DeformWeightsNormalizeTest, SingleWeight)
{
  MDeformWeight weights[1];
  weights[0].def_nr = 0;
  MDeformVert vert = {weights, 1, 0};

  /* Excluded from normalized set: shouldn't be touched. */
  weights[0].weight = 0.5;
  BKE_defvert_normalize_ex(vert, {false}, {false}, {false});
  EXPECT_FLOAT_EQ(0.5, weights[0].weight);

  /* Locked: shouldn't be touched. */
  weights[0].weight = 0.5;
  BKE_defvert_normalize_ex(vert, {true}, {true}, {false});
  EXPECT_FLOAT_EQ(0.5, weights[0].weight);

  /* Unlocked: should get normalized to 1.0. */
  weights[0].weight = 0.5;
  BKE_defvert_normalize_ex(vert, {true}, {false}, {false});
  EXPECT_FLOAT_EQ(1.0, weights[0].weight);

  /* Unlocked and soft-locked: should get normalized to 1.0. */
  weights[0].weight = 0.5;
  BKE_defvert_normalize_ex(vert, {true}, {false}, {true});
  EXPECT_FLOAT_EQ(1.0, weights[0].weight);

  /* Locked and soft-locked: shouldn't be touched (locked takes precedent). */
  weights[0].weight = 0.5;
  BKE_defvert_normalize_ex(vert, {true}, {true}, {true});
  EXPECT_FLOAT_EQ(0.5, weights[0].weight);

  /* An empty "subset" flag list should be equivalent to everything being included. */
  weights[0].weight = 0.5;
  BKE_defvert_normalize_ex(vert, {}, {false}, {false});
  EXPECT_FLOAT_EQ(1.0, weights[0].weight);

  /* An empty "locked" flag list should be equivalent to everything being unlocked. */
  weights[0].weight = 0.5;
  BKE_defvert_normalize_ex(vert, {true}, {}, {false});
  EXPECT_FLOAT_EQ(1.0, weights[0].weight);

  /* Zero weight: single-group vertices are special cased for some reason to be
   * set to 1.0. */
  weights[0].weight = 0.0;
  BKE_defvert_normalize_ex(vert, {}, {}, {});
  EXPECT_FLOAT_EQ(1.0, weights[0].weight);

  /* Zero weight locked: shouldn't be touched. */
  weights[0].weight = 0.0;
  BKE_defvert_normalize_ex(vert, {}, {true}, {});
  EXPECT_FLOAT_EQ(0.0, weights[0].weight);
}

TEST_F(DeformWeightsNormalizeTest, TwoWeights)
{
  MDeformWeight weights[2];
  weights[0].def_nr = 0;
  weights[1].def_nr = 1;
  MDeformVert vert = {weights, 2, 0};

  /* Both excluded from normalized set: shouldn't be touched. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {false, false}, {false, false}, {false, false});
  EXPECT_FLOAT_EQ(0.25, weights[0].weight);
  EXPECT_FLOAT_EQ(0.25, weights[1].weight);

  /* One included: included one should be set to 1.0. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {false, true}, {false, false}, {false, false});
  EXPECT_FLOAT_EQ(0.25, weights[0].weight);
  EXPECT_FLOAT_EQ(1.0, weights[1].weight);

  /* Both included: should be normalized together. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {true, true}, {false, false}, {false, false});
  EXPECT_FLOAT_EQ(0.5, weights[0].weight);
  EXPECT_FLOAT_EQ(0.5, weights[1].weight);

  /* All flag arrays being empty should mean: included, unlocked, and not "just
   * set". So this should behave as a simple normalization across both groups. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {}, {}, {});
  EXPECT_FLOAT_EQ(0.5, weights[0].weight);
  EXPECT_FLOAT_EQ(0.5, weights[1].weight);

  /* Both included but locked: shouldn't be touched. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {}, {true, true}, {false, false});
  EXPECT_FLOAT_EQ(0.25, weights[0].weight);
  EXPECT_FLOAT_EQ(0.25, weights[1].weight);

  /* Only one locked: locked shouldn't be touched, unlocked should pick up the
   * slack for normalization. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {}, {true, false}, {false, false});
  EXPECT_FLOAT_EQ(0.25, weights[0].weight);
  EXPECT_FLOAT_EQ(0.75, weights[1].weight);

  /* Only one marked as soft-locked: soft-locked shouldn't be touched, the other
   * should pick up the slack for normalization. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {}, {false, false}, {true, false});
  EXPECT_FLOAT_EQ(0.25, weights[0].weight);
  EXPECT_FLOAT_EQ(0.75, weights[1].weight);

  /* One locked, the other marked as soft-locked: soft-locked should pick up the
   * slack for normalization. */
  weights[0].weight = 0.25;
  weights[1].weight = 0.25;
  BKE_defvert_normalize_ex(vert, {}, {true, false}, {false, true});
  EXPECT_FLOAT_EQ(0.25, weights[0].weight);
  EXPECT_FLOAT_EQ(0.75, weights[1].weight);

  /* Zero weight: shouldn't be touched. */
  weights[0].weight = 0.0;
  weights[1].weight = 0.0;
  BKE_defvert_normalize_ex(vert, {}, {false, false}, {false, false});
  EXPECT_FLOAT_EQ(0.0, weights[0].weight);
  EXPECT_FLOAT_EQ(0.0, weights[1].weight);

  /* Zero weight with one group soft-locked: soft-locked should pick up the slack. */
  weights[0].weight = 0.0;
  weights[1].weight = 0.0;
  BKE_defvert_normalize_ex(vert, {}, {false, false}, {false, true});
  EXPECT_FLOAT_EQ(0.0, weights[0].weight);
  EXPECT_FLOAT_EQ(1.0, weights[1].weight);

  /* Zero weight with both groups soft-locked: both should pick up the slack equally. */
  weights[0].weight = 0.0;
  weights[1].weight = 0.0;
  BKE_defvert_normalize_ex(vert, {}, {false, false}, {true, true});
  EXPECT_FLOAT_EQ(0.5, weights[0].weight);
  EXPECT_FLOAT_EQ(0.5, weights[1].weight);
}

TEST_F(DeformWeightsNormalizeTest, FourWeights)
{
  /* Note the out-of-order `def_nr`, which is part of this test. Further below,
   * we write the weights ordered to line up with the boolean arrays to make
   * things easier to follow. */
  MDeformWeight weights[4];
  weights[0].def_nr = 3;
  weights[1].def_nr = 0;
  weights[2].def_nr = 1;
  weights[3].def_nr = 2;
  MDeformVert vert = {weights, 4, 0};

  /* One locked, one soft-locked: the remaining two should pick up the slack. */
  weights[1].weight = 0.125;
  weights[2].weight = 0.125;
  weights[3].weight = 0.125;
  weights[0].weight = 0.0625;
  BKE_defvert_normalize_ex(vert, {}, {true, false, false, false}, {false, false, true, false});
  EXPECT_FLOAT_EQ(0.125, weights[1].weight);
  EXPECT_FLOAT_EQ(0.75 * 2.0 / 3.0, weights[2].weight);
  EXPECT_FLOAT_EQ(0.125, weights[3].weight);
  EXPECT_FLOAT_EQ(0.75 / 3.0, weights[0].weight);

  /* One locked, two soft-locked: the remaining one should pick up the slack. */
  weights[1].weight = 0.125;
  weights[2].weight = 0.125;
  weights[3].weight = 0.125;
  weights[0].weight = 0.125;
  BKE_defvert_normalize_ex(vert, {}, {true, false, false, false}, {false, true, true, false});
  EXPECT_FLOAT_EQ(0.125, weights[1].weight);
  EXPECT_FLOAT_EQ(0.125, weights[2].weight);
  EXPECT_FLOAT_EQ(0.125, weights[3].weight);
  EXPECT_FLOAT_EQ(0.625, weights[0].weight);

  /* One locked, one soft-locked, and the rest zero-weight: the soft-locked one
   * should pick up the slack. */
  weights[1].weight = 0.125;
  weights[2].weight = 0.0;
  weights[3].weight = 0.125;
  weights[0].weight = 0.0;
  BKE_defvert_normalize_ex(vert, {}, {true, false, false, false}, {false, false, true, false});
  EXPECT_FLOAT_EQ(0.125, weights[1].weight);
  EXPECT_FLOAT_EQ(0.0, weights[2].weight);
  EXPECT_FLOAT_EQ(0.875, weights[3].weight);
  EXPECT_FLOAT_EQ(0.0, weights[0].weight);

  /* One locked, two soft-locked, and the last zero-weight: the soft-locked ones
   * should pick up the slack. */
  weights[1].weight = 0.125;
  weights[2].weight = 0.125;
  weights[3].weight = 0.25;
  weights[0].weight = 0.0;
  BKE_defvert_normalize_ex(vert, {}, {true, false, false, false}, {false, true, true, false});
  EXPECT_FLOAT_EQ(0.125, weights[1].weight);
  EXPECT_FLOAT_EQ(0.875 / 3.0, weights[2].weight);
  EXPECT_FLOAT_EQ(0.875 * 2.0 / 3.0, weights[3].weight);
  EXPECT_FLOAT_EQ(0.0f, weights[0].weight);
}

/** Tests for #BKE_object_defgroup_set_name. */
class DefgroupRenameTest : public BlenderGTestBase {
 protected:
  Main *bmain = nullptr;

  void SetUp() override
  {
    bmain = BKE_main_new();
    /* #DEG_id_tag_update reads the global main. */
    G.main = bmain;
  }

  void TearDown() override
  {
    G.main = nullptr;
    BKE_main_free(bmain);
    bmain = nullptr;
  }

  Object *create_mesh_object(const char *name)
  {
    Mesh *mesh = BKE_mesh_add(bmain, name);
    Object *ob = BKE_object_add_only_object(bmain, OB_MESH, name);
    ob->data = id_cast<ID *>(mesh);
    return ob;
  }
};

TEST_F(DefgroupRenameTest, EmptyOldNameDoesNotRewriteUnsetReferences)
{
  Object *ob = create_mesh_object("Object");
  Mesh *mesh = id_cast<Mesh *>(ob->data);

  /* A vertex group with an empty name can only be created directly, RNA always
   * assigns a name. */
  bDeformGroup *dg = MEM_new<bDeformGroup>(__func__);
  ASSERT_EQ('\0', dg->name[0]);
  BLI_addtail(&mesh->vertex_group_names, dg);

  /* An unset reference, meaning "no vertex group" rather than any named group. */
  ModifierData *md = BKE_modifier_new(eModifierType_Mask);
  BLI_addtail(&ob->modifiers, md);
  MaskModifierData *mmd = reinterpret_cast<MaskModifierData *>(md);
  ASSERT_EQ('\0', mmd->vgroup[0]);

  mesh->id.recalc = 0;
  const bool renamed = BKE_object_defgroup_set_name(bmain, dg, ob, "Named");

  /* The name itself is still assigned. */
  EXPECT_STREQ("Named", dg->name);
  /* But the unset reference must not have been rewritten, and nothing was renamed. */
  EXPECT_STREQ("", mmd->vgroup);
  EXPECT_FALSE(renamed);
}

TEST_F(DefgroupRenameTest, RenamingAlwaysTagsGeometryForRecalc)
{
  Object *ob = create_mesh_object("Object");
  Mesh *mesh = id_cast<Mesh *>(ob->data);

  bDeformGroup *dg = BKE_object_defgroup_add_name(ob, "Group");
  ASSERT_NE(dg, nullptr);
  ASSERT_STREQ("Group", dg->name);

  /* Nothing references the group by name. Still, a modifier may reference it through
   * a bone name (for example bone envelopes), so the geometry needs recalculating. */
  mesh->id.recalc = 0;
  const bool renamed = BKE_object_defgroup_set_name(bmain, dg, ob, "Renamed");

  EXPECT_STREQ("Renamed", dg->name);
  EXPECT_FALSE(renamed);
  EXPECT_NE(0u, mesh->id.recalc & ID_RECALC_GEOMETRY);
}

TEST_F(DefgroupRenameTest, NoOpRenameDoesNotTagGeometryForRecalc)
{
  Object *ob = create_mesh_object("Object");
  Mesh *mesh = id_cast<Mesh *>(ob->data);

  bDeformGroup *dg = BKE_object_defgroup_add_name(ob, "Group");
  ASSERT_NE(dg, nullptr);

  /* Renaming to the current name is a no-op, so nothing should be tagged. */
  mesh->id.recalc = 0;
  const bool renamed = BKE_object_defgroup_set_name(bmain, dg, ob, "Group");

  EXPECT_STREQ("Group", dg->name);
  EXPECT_FALSE(renamed);
  EXPECT_EQ(0u, mesh->id.recalc & ID_RECALC_GEOMETRY);
}

}  // namespace blender::bke::tests
