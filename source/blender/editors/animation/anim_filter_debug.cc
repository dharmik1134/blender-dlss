/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "ED_anim_filter_debug.hh"

namespace blender::ed::animfilter {

std::ostream &operator<<(std::ostream &stream, const DataChannelType type)
{
  switch (type) {
    case DataChannelType::FCURVE:
      stream << "FCURVE";
      break;
    case DataChannelType::GREASE_PENCIL:
      stream << "GREASE_PENCIL";
      break;
    case DataChannelType::DRIVER:
      stream << "DRIVER";
      break;
  }
  return stream;
}

std::ostream &operator<<(std::ostream &stream, const AnimationChannelType type)
{
  switch (type) {
    case AnimationChannelType::UNKNOWN:
      stream << "UNKNOWN";
      break;
    case AnimationChannelType::DATA:
      stream << "DATA";
      break;
    case AnimationChannelType::SUMMARY:
      stream << "SUMMARY";
      break;
  }
  return stream;
}

std::ostream &operator<<(std::ostream &stream, const ChannelTagType type)
{
  switch (type) {
    case ChannelTagType::FCURVE_GROUP:
      stream << "FCURVE_GROUP";
      break;
    case ChannelTagType::ACTION_STRIP:
      stream << "ACTION_STRIP";
      break;
    case ChannelTagType::ACTION_LAYER:
      stream << "ACTION_LAYER";
      break;
    case ChannelTagType::ACTION_SLOT:
      stream << "ACTION_SLOT";
      break;
    case ChannelTagType::ACTION:
      stream << "ACTION";
      break;
    case ChannelTagType::BONE:
      stream << "BONE";
      break;
    case ChannelTagType::ANIMATED_ID:
      stream << "ANIMATED_ID";
      break;
    case ChannelTagType::SHAPE_KEY:
      stream << "SHAPE_KEY";
      break;
    case ChannelTagType::GREASEPENCIL_GROUP:
      stream << "GREASEPENCIL_GROUP";
      break;
    case ChannelTagType::ACTION_CHANNELBAG:
      stream << "ACTION_CHANNELBAG";
      break;
  }
  return stream;
}

std::ostream &operator<<(std::ostream &stream, const ChannelTag &tag)
{
  stream << tag.tag_type() << " '" << tag.label() << "'";
  return stream;
}

std::ostream &operator<<(std::ostream &stream, const ChannelTagSet &tagset)
{
  stream << "[";
  bool is_first = true;
  for (const ChannelTag &tag : tagset.all()) {
    if (!is_first) {
      stream << "; ";
    }
    is_first = false;
    stream << tag;
  }
  stream << "]";
  return stream;
}

std::ostream &operator<<(std::ostream &stream, const ChannelTagStack &tagstack)
{
  stream << "[";
  bool is_first = true;
  for (const ChannelTag &tag : tagstack.snapshot()) {
    if (!is_first) {
      stream << "; ";
    }
    is_first = false;
    stream << tag;
  }
  stream << "]";
  return stream;
}

std::ostream &operator<<(std::ostream &stream, const ParsedSourcePath &rna_path)
{
  if (rna_path.items.is_empty()) {
    stream << "-empty path-";
  }
  else {
    stream << rna_path.to_string();
  }
  return stream;
}

std::ostream &operator<<(std::ostream &stream, const CollectionFilters &filters)
{
  stream << "CollectionFilters("
         << "only_selected=" << filters.only_selected << ", "
         << "show_hidden=" << filters.show_hidden << ", "
         << "only_errors=" << filters.only_errors << ", "
         << "ignore_modifier_ids=" << filters.ignore_modifier_ids << ", "
         << "use_filter_text_invert=" << filters.use_filter_text_invert << ", "
         << "filter_text=" << filters.filter_text << ", "
         << "channel_type_allowlist=" << filters.channel_type_allowlist.size() << "items, "
         << "id_type_blocklist=" << filters.id_type_blocklist.size() << " items"
         << ")";
  return stream;
}
std::ostream &operator<<(std::ostream &stream, const GroupingParameters &params)
{
  stream << "GroupingParameters("
         << "tag_order=";
  for (const ChannelTagType tag_type : params.tag_order) {
    stream << tag_type << ", ";
  }
  stream << "use_minimal_grouping=" << params.use_minimal_grouping << ")";
  return stream;
}

}  // namespace blender::ed::animfilter
