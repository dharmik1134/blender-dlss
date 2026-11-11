/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bmesh
 *
 * Create faces or edges (F-key by default).
 */

#include "MEM_guardedalloc.h"

#include "BLI_listbase.hh"
#include "BLI_math_vector_c.hh"
#include "BLI_set.hh"

#include "bmesh.hh"

#include "intern/bmesh_operators_private.hh" /* own include */

namespace blender {

#define ELE_NEW 1
#define ELE_OUT 2

static Vector<BMEdge *> edgenet_build_exclusion_list(BMesh *bm, float angle_limit);

void bmo_contextual_create_exec(BMesh *bm, BMOperator *op)
{
  /* NOTE(@ideasman42): doing the best thing here isn't always easy create vs dissolve,
   * its nice to support but it _really_ gives issues we might have to not call dissolve. */

  BMOIter oiter;
  BMHeader *h;
  int totv = 0, tote = 0, totf = 0;
  const short mat_nr = BMO_slot_int_get(op->slots_in, "mat_nr");
  const bool use_smooth = BMO_slot_bool_get(op->slots_in, "use_smooth");

  /* count number of each element type we were passe */
  BMO_ITER (h, &oiter, op->slots_in, "geom", BM_VERT | BM_EDGE | BM_FACE) {
    switch (h->htype) {
      case BM_VERT:
        BMO_vert_flag_enable(bm, (BMVert *)h, ELE_NEW);
        totv++;
        break;
      case BM_EDGE:
        BMO_edge_flag_enable(bm, (BMEdge *)h, ELE_NEW);
        tote++;
        break;
      case BM_FACE:
        BMO_face_flag_enable(bm, (BMFace *)h, ELE_NEW);
        totf++;
        break;
    }
  }

  /* --- Support Edge Creation ---
   * simple case when we only have 2 verts selected.
   */
  if (totv == 2 && tote == 0 && totf == 0) {
    BMVert *verts[2];
    BMEdge *e;

    if (BMO_iter_as_array(op->slots_in, "geom", BM_VERT, reinterpret_cast<void **>(verts), 2) == 2)
    {
      /* create edge */
      e = BM_edge_create(bm, verts[0], verts[1], nullptr, BM_CREATE_NO_DOUBLE);
      BMO_edge_flag_enable(bm, e, ELE_OUT);
      tote += 1;
      BMO_slot_buffer_from_enabled_flag(bm, op, op->slots_out, "edges.out", BM_EDGE, ELE_OUT);
    }
    return;
  }

  /* --- Support for Special Case ---
   * where there is a contiguous edge ring with one isolated vertex.
   *
   * This example shows 2 edges created from 3 verts
   * with 1 free standing vertex. Dotted lines denote the 2 edges that are created.
   *
   * note that this works for any sided shape.
   *
   * +--------+
   * |        .
   * |        .
   * |        .
   * |        .
   * +........+ <-- starts out free standing.
   */

  /* Here we check for consistency and create 2 edges */
  if (totf == 0 && totv >= 4 && totv == tote + 2) {
    /* find a free standing vertex and 2 endpoint verts */
    BMVert *v, *v_free = nullptr, *v_a = nullptr, *v_b = nullptr;
    bool ok = true;

    BMO_ITER (v, &oiter, op->slots_in, "geom", BM_VERT) {
      /* count how many flagged edges this vertex uses */
      const int tot_edges = BMO_iter_elem_count_flag(bm, BM_EDGES_OF_VERT, v, ELE_NEW, true);
      if (tot_edges == 0) {
        /* only accept 1 free vert */
        if (v_free == nullptr) {
          v_free = v;
        }
        else {
          ok = false;
        } /* only ever want one of these */
      }
      else if (tot_edges == 1) {
        if (v_a == nullptr) {
          v_a = v;
        }
        else if (v_b == nullptr) {
          v_b = v;
        }
        else {
          ok = false;
        } /* only ever want 2 of these */
      }
      else if (tot_edges == 2) {
        /* do nothing, regular case */
      }
      else {
        ok = false; /* if a vertex has 3+ edge users then cancel - this is only simple cases */
      }

      if (ok == false) {
        break;
      }
    }

    if (ok == true && v_free && v_a && v_b) {
      BMEdge *e;

      e = BM_edge_create(bm, v_free, v_a, nullptr, BM_CREATE_NO_DOUBLE);
      BMO_edge_flag_enable(bm, e, ELE_NEW);

      e = BM_edge_create(bm, v_free, v_b, nullptr, BM_CREATE_NO_DOUBLE);
      BMO_edge_flag_enable(bm, e, ELE_NEW);
      tote += 2;
    }
  }
  /* --- end special case support, continue as normal --- */

  /* -------------------------------------------------------------------- */
  /* EdgeNet Create */
  if (tote != 0) {

    /* Special case - when 2-manifold open shells are fully selected we hide them from edgenet
     * create this is needed for dissolve to behave more consistently.
     *
     * The following examples illustrate the problem
     * 1. A fully selected 2-manifold 2-faced open shell made of faces joined by single edge
     *    (such as a quad split down the middle)
     * 2. A fully selected 2-manifold N-faced open shell made of faces joined by single edges
     *    (such as a grid)
     * 3. A fully selected 2-manifold N-faced open shell made of faces joined by multiple edges
     *    (such as a grid where the interior edges have been subdivided)
     *
     * Currently edgenet will reject the first, which falls through to dissolve below. It will not
     * reject the second or third, which leads to an inconsistent user experience with respect to
     * the behavior of the dissolve fall-through. Since this is a issue specifically for contextual
     * create, the least intrusive solution is to build a list of excluded edges to hide from
     * edgenet create.
     *
     * Note that the exclusion list is crafted specifically to preserve two other behaviors present
     * today that users rely on:
     * 1. Filling holes in selections.
     * 2. Filling holes in non-planar sheets
     *
     * It achieves the first by counting the number of boundary loops incident on a shell. If the
     * number is not exactly one, the exclusion list is empty and edgenet create proceeds as
     * normal. This means that operations like capping the ends of cylinders work as expected.
     *
     * It achieves the second by calculating the average face-area-weighted normal for the entire
     * shell and comparing each face normal against it. If the angle between any face in the shell
     * and this normal is greater than a given tolerance, the shell is considered non-planar and
     * it's boundary is not added to the exclusion list. This means that operations like capping
     * the ends of cones or hemispheres works as expected.
     */
    Vector<BMEdge *> exclusion_list;
    float angle_limit = BMO_slot_float_get(op->slots_in, "angle_limit");
    if (totf != 0 && angle_limit > 0.0f) {
      exclusion_list = edgenet_build_exclusion_list(bm, angle_limit);
    }
    for (BMEdge *excluded_edge : exclusion_list) {
      /* Assumes face selection has been flushed to edges. */
      BMO_edge_flag_disable(bm, excluded_edge, ELE_NEW);
    }

    /* call edgenet prepare op so additional face creation cases work */
    BMOperator op_sub;
    BMO_op_initf(bm, &op_sub, op->flag, "edgenet_prepare edges=%fe", ELE_NEW);
    BMO_op_exec(bm, &op_sub);
    BMO_slot_buffer_flag_enable(bm, op_sub.slots_out, "edges.out", BM_EDGE, ELE_NEW);
    BMO_op_finish(bm, &op_sub);

    BMO_op_initf(bm,
                 &op_sub,
                 op->flag,
                 "edgenet_fill edges=%fe mat_nr=%i use_smooth=%b sides=%i",
                 ELE_NEW,
                 mat_nr,
                 use_smooth,
                 10000);

    BMO_op_exec(bm, &op_sub);

    /* return if edge net create did something */
    if (BMO_slot_buffer_len(op_sub.slots_out, "faces.out")) {
      BMO_slot_copy(&op_sub, slots_out, "faces.out", op, slots_out, "faces.out");
      BMO_op_finish(bm, &op_sub);
      return;
    }

    BMO_op_finish(bm, &op_sub);

    /* Unhide the exclusion list */
    for (BMEdge *excluded_edge : exclusion_list) {
      BMO_edge_flag_enable(bm, excluded_edge, ELE_NEW);
    }
  }

  /* -------------------------------------------------------------------- */
  /* Dissolve Face */

  if (totf != 0) { /* should be (totf > 1)... see below */
    /* NOTE: allow this to run on single faces so running on a single face
     * won't go on to create a face, treating them as random */
    BMOperator op_sub;
    BMO_op_initf(bm, &op_sub, op->flag, "dissolve_faces faces=%ff", ELE_NEW);
    BMO_op_exec(bm, &op_sub);

    /* if we dissolved anything, then return */
    if (BMO_slot_buffer_len(op_sub.slots_out, "region.out")) {
      BMO_slot_copy(&op_sub, slots_out, "region.out", op, slots_out, "faces.out");
      BMO_op_finish(bm, &op_sub);
      return;
    }

    BMO_op_finish(bm, &op_sub);
  }

  /* -------------------------------------------------------------------- */
  /* Fill EdgeLoop's - fills isolated loops, different from edgenet */
  if (tote > 2) {
    BMOperator op_sub;
    /* NOTE: in most cases 'edgenet_fill' will handle this case since in common cases
     * users fill in empty spaces, however its possible to have an edge selection around
     * existing geometry that makes 'edgenet_fill' fail. */
    BMO_op_initf(bm, &op_sub, op->flag, "edgeloop_fill edges=%fe", ELE_NEW);
    BMO_op_exec(bm, &op_sub);

    /* return if edge loop fill did something */
    if (BMO_slot_buffer_len(op_sub.slots_out, "faces.out")) {
      BMO_slot_copy(&op_sub, slots_out, "faces.out", op, slots_out, "faces.out");
      BMO_op_finish(bm, &op_sub);
      return;
    }

    BMO_op_finish(bm, &op_sub);
  }

  /* -------------------------------------------------------------------- */
  /* Continue with ad-hoc fill methods since operators fail,
   * edge, vcloud... may add more */

  if (false) { /* nice feature but perhaps it should be a different tool? */

    /* tricky feature for making a line/edge from selection history...
     *
     * Rather than do nothing, when 5+ verts are selected, check if they are in our history,
     * when this is so, we can make edges from them, but _not_ a face,
     * if it is the intention to make a face the user can just hit F again
     * since there will be edges next time around.
     *
     * if all history verts have ELE_NEW flagged and the total number of history verts == totv,
     * then we know the history contains all verts here and we can continue...
     */
    int tot_ese_v = 0;

    for (BMEditSelection &ese : bm->selected) {
      if (ese.htype == BM_VERT) {
        if (BMO_vert_flag_test(bm, (BMVert *)ese.ele, ELE_NEW)) {
          tot_ese_v++;
        }
        else {
          /* unflagged vert means we are not in sync */
          tot_ese_v = -1;
          break;
        }
      }
    }

    if (tot_ese_v == totv) {
      BMVert *v_prev = nullptr;
      /* yes, all select-history verts are accounted for, now make edges */

      for (BMEditSelection &ese : bm->selected) {
        if (ese.htype == BM_VERT) {
          BMVert *v = reinterpret_cast<BMVert *>(ese.ele);
          if (v_prev) {
            BMEdge *e = BM_edge_create(bm, v, v_prev, nullptr, BM_CREATE_NO_DOUBLE);
            BMO_edge_flag_enable(bm, e, ELE_OUT);
          }
          v_prev = v;
        }
      }
    }
    BMO_slot_buffer_from_enabled_flag(bm, op, op->slots_out, "edges.out", BM_EDGE, ELE_OUT);
    /* done creating edges */

    return;
  }

  /* -------------------------------------------------------------------- */
  /* Fill Vertex Cloud
   *
   * last resort when all else fails.
   */
  if (totv > 2) {
    /* TODO: some of these vertices may be connected by edges,
     * this connectivity could be used rather than treating
     * them as a bunch of isolated verts. */

    BMVert **vert_arr = MEM_new_array_uninitialized<BMVert *>(totv, __func__);
    BMFace *f;

    totv = BMO_iter_as_array(
        op->slots_in, "geom", BM_VERT, reinterpret_cast<void **>(vert_arr), totv);

    BM_verts_sort_radial_plane(vert_arr, totv);

    /* create edges and find the winding (if faces are attached to any existing edges) */
    f = BM_face_create_ngon_verts(bm, vert_arr, totv, nullptr, BM_CREATE_NO_DOUBLE, true, true);

    if (f) {
      BMO_face_flag_enable(bm, f, ELE_OUT);
      f->mat_nr = mat_nr;
      if (use_smooth) {
        BM_elem_flag_enable(f, BM_ELEM_SMOOTH);
      }
      BM_face_copy_shared(bm, f, nullptr, nullptr);
      BMO_slot_buffer_from_enabled_flag(bm, op, op->slots_out, "faces.out", BM_FACE, ELE_OUT);
    }

    MEM_delete(vert_arr);
  }
}

static BMLoop *edgenet_boundary_loop_next(BMLoop *l, BMVert *v)
{
  while (true) {
    l = BM_loop_other_edge_loop(l, v);
    if (l->radial_next == l) {
      return l; /* boundary edge */
    }
    l = l->radial_next;
  }
}

static int edgenet_find_shell_boundaries(Span<BMFace *> faces)
{

  Set<BMLoop *> visited;
  int boundaries = 0;
  for (const BMFace *face : faces) {
    BMLoop *first_loop = BM_FACE_FIRST_LOOP(face);
    BMLoop *current_loop = first_loop;
    do {
      /* If we aren't on a boundary edge, then this is not a valid place to start traversal. */
      if (current_loop->radial_next->f != face) {
        continue;
      }

      if (visited.contains(current_loop)) {
        continue;
      }

      boundaries++;
      BMLoop *boundary_loop = current_loop;
      BMVert *boundary_vert = current_loop->next->v;
      do {
        visited.add(boundary_loop);

        boundary_loop = edgenet_boundary_loop_next(boundary_loop, boundary_vert);
        boundary_vert = BM_edge_other_vert(boundary_loop->e, boundary_vert);
      } while (boundary_loop != current_loop);
    } while ((current_loop = current_loop->next) != first_loop);
  }
  return boundaries;
}

static bool edgenet_has_unhandled_topology(BMFace *f)
{
  BMLoop *first_loop = BM_FACE_FIRST_LOOP(f);
  BMLoop *current_loop = first_loop;
  do {
    if (BM_edge_face_count_is_over(current_loop->e, 2) || !BM_vert_is_manifold(current_loop->v)) {
      return true;
    }
  } while ((current_loop = current_loop->next) != first_loop);
  return false;
}

static bool edgenet_has_boundary_loop(BMFace *f)
{
  BMLoop *first_loop = BM_FACE_FIRST_LOOP(f);
  BMLoop *current_loop = first_loop;
  do {
    if (current_loop->radial_next->f == current_loop->f) {
      return true;
    }
  } while ((current_loop = current_loop->next) != first_loop);
  return false;
}

static bool edgenet_shell_is_planar(Span<BMFace *> shell, const float angle_limit)
{
  /* This is a heuristic - we are taking an area weighted average normal as a measure
   *  of where the surface is "pointing". Any normals that deviate from this average too much
   *  we take as an indicator the surface is too curved to safely dissolve.
   */
  float average_normal[3] = {0.0f, 0.0f, 0.0f};
  for (BMFace *face : shell) {
    madd_v3_v3fl(average_normal, face->no, BM_face_calc_area(face));
  }
  if (normalize_v3(average_normal) == 0.0f) {
    /* Normals cancel out: geometrically we are close to a sphere */
    return false;
  }
  const float cos_limit = cosf(angle_limit);
  for (BMFace *face : shell) {
    if (dot_v3v3(face->no, average_normal) < cos_limit) {
      return false;
    }
  }
  return true;
}

static Vector<BMEdge *> edgenet_build_exclusion_list(BMesh *bm, float angle_limit)
{
  int *groups_array = MEM_new_array_uninitialized<int>(bm->totface, __func__);
  int (*group_index)[2];

  const int group_tot = BM_mesh_calc_face_groups(
      bm, groups_array, &group_index, nullptr, nullptr, nullptr, 0, BM_EDGE);

  BM_mesh_elem_table_ensure(bm, BM_FACE);

  Vector<BMEdge *> exclusion_list;
  for (int group_idx = 0; group_idx < group_tot; group_idx++) {
    const int start = group_index[group_idx][0];
    const int length = group_index[group_idx][1];
    const Span<int> face_indices(groups_array + start, length);

    /* We don't want to pay for more expensive checks in the common case
     * so first we filter by the one gate that has to be passed for the
     * feature to apply at all - the shell is completely selected.
     */
    bool all_selected = true;
    for (int idx : face_indices) {
      BMFace *group_face = BM_face_at_index(bm, idx);
      if (!BMO_face_flag_test(bm, group_face, ELE_NEW)) {
        all_selected = false;
        break;
      }
    }
    if (!all_selected) {
      continue;
    }

    /* Second check - is the shell even open? */
    bool has_boundary_edges = false;
    for (int idx : face_indices) {
      BMFace *group_face = BM_face_at_index(bm, idx);

      if (edgenet_has_boundary_loop(group_face)) {
        has_boundary_edges = true;
        break;
      }
    }
    if (!has_boundary_edges) {
      continue;
    }

    /* Finally and probably most expensive check - non-manifold conditions. */
    bool has_unhandled_topology = false;
    for (int idx : face_indices) {
      BMFace *group_face = BM_face_at_index(bm, idx);
      if (edgenet_has_unhandled_topology(group_face)) {
        has_unhandled_topology = true;
        break;
      }
    }
    if (has_unhandled_topology) {
      continue;
    }

    Vector<BMFace *> shell;
    shell.reserve(face_indices.size());
    for (const int idx : face_indices) {
      shell.append(BM_face_at_index(bm, idx));
    }

    int boundaries = edgenet_find_shell_boundaries(shell);
    if (boundaries != 1) {
      continue;
    }

    if (!edgenet_shell_is_planar(shell, angle_limit)) {
      continue;
    }

    for (BMFace *face : shell) {
      BMLoop *first_loop = BM_FACE_FIRST_LOOP(face);
      BMLoop *current_loop = first_loop;
      do {
        exclusion_list.append(current_loop->e);
      } while ((current_loop = current_loop->next) != first_loop);
    }
  }
  MEM_delete(groups_array);
  MEM_delete(group_index);

  return exclusion_list;
}
}  // namespace blender
