/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup freestyle
 * \brief Class to build a Node Tree designed to be displayed from a set of strokes structure.
 */

#include "Stroke.h"

#include "../scene_graph/LineRep.h"

#include "MEM_guardedalloc.h"

namespace Freestyle {

class StrokeTessellator {
 public:
  inline StrokeTessellator()
  {
    _FrsMaterial.setDiffuse(0, 0, 0, 1);
    _overloadFrsMaterial = false;
  }

  virtual ~StrokeTessellator() {}

  /** Builds a line rep contained from a Stroke */
  LineRep *Tessellate(Stroke *iStroke);

  /** Builds a set of lines rep contained under a NodeShape, itself contained under a NodeGroup
   *  from a set of strokes.
   */
  template<class StrokeIterator> NodeGroup *Tessellate(StrokeIterator begin, StrokeIterator end);

  inline void setFrsMaterial(const FrsMaterial &iMaterial)
  {
    _FrsMaterial = iMaterial;
    _overloadFrsMaterial = true;
  }

  inline const FrsMaterial &frs_material() const
  {
    return _FrsMaterial;
  }

 private:
  FrsMaterial _FrsMaterial;
  bool _overloadFrsMaterial;

  MEM_CXX_CLASS_ALLOC_FUNCS("Freestyle:StrokeTessellator")
};

} /* namespace Freestyle */
