/* SPDX-FileCopyrightText: 2012-2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup freestyle
 * \brief Class to build a Node Tree designed to be displayed from a Silhouette View Map structure.
 */

#include "ViewMapTessellator.h"

namespace Freestyle {

NodeGroup *ViewMapTessellator::Tessellate(ViewMap *iViewMap)
{
  if (iViewMap->ViewEdges().empty()) {
    return nullptr;
  }

  const vector<ViewEdge *> &viewedges = iViewMap->ViewEdges();
  return Tessellate(viewedges.begin(), viewedges.end());
}

NodeGroup *ViewMapTessellator::Tessellate(WShape * /*iWShape*/)
{
  return nullptr;
}

} /* namespace Freestyle */
