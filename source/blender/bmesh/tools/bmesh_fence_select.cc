/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bmesh
 *
 * Find face pairs that are "fenced" in by a closed loop of edges.
 */

#include <array>
#include <optional>
#include <utility>

#include "bmesh.hh"
#include "bmesh_fence_select.hh" /* own include */

#include "BLI_map.hh"
#include "BLI_set.hh"
#include "BLI_stack.hh"

namespace blender {
using FacePair = std::array<BMFace *, 2>;

static std::optional<FacePair> fence_walk(BMFace *start_face, Set<BMEdge *> &fence)
{
  Vector<BMFace *, 3> visited_faces;
  Stack<BMFace *> unvisited_faces;
  unvisited_faces.push(start_face);
  while (unvisited_faces.size() > 0) {
    BMFace *current_face = unvisited_faces.pop();
    if (BM_elem_flag_test(current_face, BM_ELEM_HIDDEN)) {
      /* If we hit a hidden face - stop. */
      return std::nullopt;
    }
    if (visited_faces.contains(current_face)) {
      continue;
    }
    visited_faces.append(current_face);

    /* If we have visited more than 2 faces, we are on the wrong side of the fence.*/
    if (visited_faces.size() > 2) {
      return std::nullopt;
    }

    BMLoop *first_loop = BM_FACE_FIRST_LOOP(current_face);
    BMLoop *current_loop = first_loop;
    do {
      BMEdge *current_edge = current_loop->e;
      if (fence.contains(current_edge)) {
        continue;
      }

      BMFace *neighbor_face = current_loop->radial_next->f;
      if (neighbor_face == current_face) {
        /* We have reached the edge of a shell without the fence stopping us. */
        return std::nullopt;
      }

      if (visited_faces.contains(neighbor_face)) {
        continue;
      }
      unvisited_faces.push(neighbor_face);
    } while ((current_loop = current_loop->next) != first_loop);
  }

  if (visited_faces.size() != 2) {
    return std::nullopt;
  }
  return FacePair{visited_faces[0], visited_faces[1]};
}

static bool is_invalid_fence(FacePair &face_pair, Set<BMEdge *> &fence)
{
  int total_fence_edges = 0;
  BMEdge *starting_edge = nullptr;
  for (int idx = 0; idx < 2; idx++) {
    BMFace *face = face_pair[idx];
    BMLoop *first_loop = BM_FACE_FIRST_LOOP(face);
    BMLoop *current_loop = first_loop;
    do {
      if (fence.contains(current_loop->e)) {
        starting_edge = current_loop->e;
        total_fence_edges += 1;
      }
    } while ((current_loop = current_loop->next) != first_loop);
  }

  /* Walk around the fence edges that are reachable from starting_edge,
   * counting how many we can reach. If we can reach all of them, then the fence
   * edges form a single loop.
   */

  Set<BMEdge *> visited_fence_edges;
  Stack<BMEdge *> unvisited_fence_edges;
  unvisited_fence_edges.push(starting_edge);
  while (unvisited_fence_edges.size() > 0) {
    BMEdge *current_edge = unvisited_fence_edges.pop();
    if (visited_fence_edges.contains(current_edge)) {
      continue;
    }
    visited_fence_edges.add(current_edge);
    for (int idx = 0; idx < 2; idx++) {
      BMVert *current_vert = (idx == 0) ? current_edge->v1 : current_edge->v2;
      BMIter iter;
      BMEdge *neighbor_edge;

      int fence_edges_at_vert = 0;
      BM_ITER_ELEM (neighbor_edge, &iter, current_vert, BM_EDGES_OF_VERT) {
        /* Test whether or not this edge is even part of the user selection */
        if (!fence.contains(neighbor_edge)) {
          continue;
        }

        /* Test whether or not either face in the face pair is in the radial cycle
         * of this edge. If not, then this edge is not part of the fence loop. */
        bool first_face_found = BM_edge_in_face(neighbor_edge, face_pair[0]);
        bool second_face_found = BM_edge_in_face(neighbor_edge, face_pair[1]);
        if (!first_face_found && !second_face_found) {
          continue;
        }

        /* Two cases -
         * 1. The inner and outer boundary loops of an annulus might
         *    touch at a vertex. In this case, we will have more than 2 fence edges
         *    at the vertex.
         * 2. The fence might have an edge that is shared between the two faces in
         *    the face pair. In this case tracing the loop around the potential joined face
         *    would have a face that "doubles back" on itself, or two loops in the same face
         *    sharing the same edge. BMesh can't represent this, so we reject it.
         */
        fence_edges_at_vert += 1;
        if (fence_edges_at_vert > 2) {
          return true;
        }

        if (visited_fence_edges.contains(neighbor_edge)) {
          continue;
        }
        unvisited_fence_edges.push(neighbor_edge);
      }
    }
  }
  return visited_fence_edges.size() != total_fence_edges;
}

static bool is_same_fence(FacePair &a, FacePair &b, Set<BMEdge *> &fence)
{
  Set<BMEdge *> fence_edges[2];
  for (int pair_idx = 0; pair_idx < 2; pair_idx++) {
    FacePair &face_pair = (pair_idx == 0) ? a : b;
    for (int face_idx = 0; face_idx < 2; face_idx++) {
      BMFace *face = face_pair[face_idx];
      BMLoop *first_loop = BM_FACE_FIRST_LOOP(face);
      BMLoop *current_loop = first_loop;
      do {
        if (fence.contains(current_loop->e)) {
          fence_edges[pair_idx].add(current_loop->e);
        }
      } while ((current_loop = current_loop->next) != first_loop);
    }
  }
  return fence_edges[0] == fence_edges[1];
}

static BMFace *face_across_fence(BMFace *face, const Set<BMEdge *> &fence)
{
  BMLoop *first_loop = BM_FACE_FIRST_LOOP(face);
  BMLoop *current_loop = first_loop;
  do {
    if (fence.contains(current_loop->e)) {
      return current_loop->radial_next->f;
    }
  } while ((current_loop = current_loop->next) != first_loop);
  return nullptr;
}

static bool is_two_face_shell(BMFace *a, BMFace *b)
{
  for (int idx = 0; idx < 2; idx++) {
    BMLoop *first_loop = BM_FACE_FIRST_LOOP(a);
    BMLoop *current_loop = first_loop;
    do {
      BMFace *neighbor = current_loop->radial_next->f;
      if (neighbor != a && neighbor != b) {
        return false;
      }
    } while ((current_loop = current_loop->next) != first_loop);
    std::swap(a, b);
  }
  return true;
}

/* Identify face pairs that are bounded by a "fence" of edges and return them. */
FenceSelection BM_mesh_fence_select(Span<BMEdge *> edges)
{
  Vector<FacePair> face_pairs;
  Set<BMFace *> visited_faces;
  Set<BMEdge *> fence{edges};

  FenceSelection selection;
  for (BMEdge *edge : edges) {
    int count = BM_edge_face_count(edge);
    if (count == 0) {
      /*
       * This situation is handled by edgenet fill.
       */
      return selection;
    }
  }

  /* The basic algorithm is as follows:
   *  1. Iterate over the supplied edges
   *  2. For every face incident on that edge, perform a simple flood fill
   *  3. During the flood fill, if we encounter a fence edge, stop.
   *  4. The flood fill only ever returns exactly two faces and has early termination criteria
   *     to avoid excessive work.
   */
  for (BMEdge *edge : edges) {
    BMLoop *first_loop = edge->l;
    BMLoop *current_loop = first_loop;
    do {
      if (visited_faces.contains(current_loop->f)) {
        continue;
      }
      std::optional<FacePair> face_pair = fence_walk(current_loop->f, fence);
      if (face_pair.has_value()) {
        face_pairs.append(face_pair.value());
        visited_faces.add(face_pair.value()[0]);
        visited_faces.add(face_pair.value()[1]);
      }
    } while ((current_loop = current_loop->radial_next) != first_loop);
  }

  if (face_pairs.size() == 0) {
    return selection;
  }

  /* Special case: two pairs may be joined by a loop that is identical, such as a tetrahedron. */
  Vector<FacePair> unique_pairs;
  Map<BMFace *, int> face_pair_map;
  for (const int pair_idx : face_pairs.index_range()) {
    for (int face_idx = 0; face_idx < 2; face_idx++) {
      face_pair_map.add(face_pairs[pair_idx][face_idx], pair_idx);
    }
  }

  for (const int pair_idx : face_pairs.index_range()) {
    FacePair &face_pair_a = face_pairs[pair_idx];

    /* Find the pair on the other side of the fence, if there is one. */
    BMFace *face_across = face_across_fence(face_pair_a[0], fence);
    const int other_idx = face_pair_map.lookup_default(face_across, -1);

    /* Keep the first of two identical pairs, so one side still gets dissolved. */
    const bool is_duplicate = other_idx != -1 && other_idx < pair_idx &&
                              is_same_fence(face_pair_a, face_pairs[other_idx], fence);
    if (!is_duplicate) {
      unique_pairs.append(face_pair_a);
    }
  }

  /* Another special case - the edges that fence in a pair may actually not be valid. Some
   * examples:
   * 1. The fence edges may not form a single loop as is the case with an annulus.
   * 2. A variant of 1, the annulus may have a vertex where the inner and outer loops touch.
   * 3. The fence edges may include an edge that is shared between the two faces in the pair but
   * does not connect one face to the other.
   *
   * Arguably 3 should be supported while disallowing 1 and 2. In practice we get 3 in the process
   * of filtering the first two cases. I don't think there is a compelling reason to make this more
   * complex than it already is.
   */
  unique_pairs.remove_if([&](FacePair &face_pair) { return is_invalid_fence(face_pair, fence); });

  /* Find fence edges that are part of isolated shells. */
  for (FacePair &face_pair : unique_pairs) {
    BMFace *a = face_pair[0];
    BMFace *b = face_pair[1];
    if (!is_two_face_shell(a, b)) {
      continue;
    }
    for (BMFace *face : {a, b}) {
      BMLoop *first_loop = BM_FACE_FIRST_LOOP(face);
      BMLoop *current_loop = first_loop;
      do {
        if (fence.contains(current_loop->e)) {
          selection.shell_fence_edges.append(current_loop->e);
        }
      } while ((current_loop = current_loop->next) != first_loop);
    }
  }

  for (FacePair &face_pair : unique_pairs) {
    selection.fenced_faces.append(face_pair[0]);
    selection.fenced_faces.append(face_pair[1]);
  }
  return selection;
}
}  // namespace blender
