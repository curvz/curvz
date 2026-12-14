// curvz_utils.cpp ─────────────────────────────────────────────────────────
// See curvz_utils.hpp for design notes and the SVG-id contract.

#include "curvz_utils.hpp"
#include "CoordSpace.hpp"    // s237 m1 — Y-flip seam for user-space pumps
#include "CurvzDocument.hpp" // s132 m2 — doc.layers for counting pumps
#include "CurvzLog.hpp"      // s126: diagnostics for confirm callback path
#include "CurvzProject.hpp"  // s167 m1 — find_by_iid walks project docs
#include "SceneNode.hpp"     // FillStyle, GradientStop, SceneNode walk
#include "scripting/Scriptable.hpp" // s199 m1 — force_unregister_subtree pump

#include <pango/pango.h>   // s330 — real PANGO_ATTR_* enum (no hardcoded ids)
#include <pango/pangocairo.h>  // s357 m3-fix — draw_hyphen_dash (paint dash)
#include <algorithm>
#include <cctype>
#include <chrono> // s269 m2 — trim_heap elapsed-us timing
#include <cmath>
#include <cstdio> // s236 m1 — snprintf for fmt2 in path-d emitter
#include <cstdlib> // s294 m5a — getenv for ~/.config seam in welcome resolver
#include <cstring>
#include <random>  // s294 m5a — random pick from ~/.config/curvz/welcome/
#include <sstream> // s236 m1 — ostringstream for path-d emitter
#include <string>
#include <vector>

#ifdef __GLIBC__
#include <malloc.h> // s269 m2 — malloc_trim for trim_heap pump
#endif

// s125 m2a — dialog factory. Heavy widget includes go here, not in the
// header, so consumers of the small utility pumps don't pay for them.
#include <filesystem>         // s145 m4 — initial-folder seed in path-row
#include <gdk/gdkkeysyms.h>   // GDK_KEY_Escape, GDK_KEY_Return
#include <giomm/file.h>       // s145 m4 — FileDialog set_initial_folder/file
#include <glibmm/main.h>      // s126: Glib::signal_idle for deferred delete
#include <gtkmm/adjustment.h> // Gtk::Adjustment::create for SpinButton
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/checkbutton.h>
#include <gtkmm/dropdown.h>
#include <gtkmm/entry.h>
#include <gtkmm/eventcontrollerfocus.h> // s145 m4 — focus-leave commit in path-row
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/filedialog.h> // s145 m4 — Browse button in path-override row
#include <gtkmm/grid.h>
#include <gtkmm/label.h>
#include <gtkmm/spinbutton.h>
#include <gtkmm/stringlist.h>

namespace curvz::utils {

// Pilcrow separator. UTF-8: 0xC2 0xB6. Defined here once.
static const std::string kPilcrow = "\xC2\xB6";

// ── sanitise_for_xml_id ─────────────────────────────────────────────
std::string sanitise_for_xml_id(const std::string &name) {
  std::string out;
  out.reserve(name.size());

  bool last_was_underscore = false;
  size_t i = 0;
  while (i < name.size()) {
    // Strip the pilcrow (key trap). UTF-8 byte pair.
    if (i + 1 < name.size() && (unsigned char)name[i] == 0xC2 &&
        (unsigned char)name[i + 1] == 0xB6) {
      i += 2;
      continue;
    }

    const unsigned char c = (unsigned char)name[i];

    if (std::isspace(c)) {
      if (!last_was_underscore) {
        out.push_back('_');
        last_was_underscore = true;
      }
      ++i;
      continue;
    }

    const bool is_alnum = std::isalnum(c) != 0;
    const bool is_allowed = is_alnum || c == '-' || c == '_' || c == '.';
    if (is_allowed) {
      out.push_back((char)c);
      last_was_underscore = (c == '_');
      ++i;
      continue;
    }

    // Anything else (specials, multi-byte Unicode) is dropped.
    ++i;
  }

  // XML id can't start with a digit, hyphen, or dot. If we landed on
  // one of those (or empty), prepend '_'.
  if (out.empty() || std::isdigit((unsigned char)out[0]) || out[0] == '-' ||
      out[0] == '.') {
    out.insert(out.begin(), '_');
  }

  return out;
}

// ── short_iid ───────────────────────────────────────────────────────
std::string short_iid(const std::string &iid) {
  if (iid.size() <= 8)
    return iid;
  return iid.substr(0, 8);
}

// ── encode_svg_id ───────────────────────────────────────────────────
std::string encode_svg_id(const std::string &name, const std::string &iid) {
  const bool name_empty = name.empty();
  const bool iid_empty = iid.empty();

  if (name_empty && iid_empty)
    return "";

  const std::string clean_name = name_empty ? "" : sanitise_for_xml_id(name);
  const std::string short_part = short_iid(iid);

  if (name_empty)
    return short_part;
  if (iid_empty)
    return clean_name;
  return clean_name + kPilcrow + short_part;
}

// ── doc_stem_from_name (s164: hoisted from MainWindow.cpp) ──────────
// Turn a display name like "Untitled - Default" into a clean SVG filename
// stem like "Untitled-Default" (preserving case). Runs of non-alphanumeric
// characters collapse to a single '-'; leading/trailing dashes are stripped.
// Returns "icon" if the result would be empty.
std::string doc_stem_from_name(const std::string &raw) {
  std::string out;
  out.reserve(raw.size());
  bool last_dash = true; // suppresses leading dashes
  for (unsigned char ch : raw) {
    if (std::isalnum(ch)) {
      out.push_back((char)ch);
      last_dash = false;
    } else if (!last_dash) {
      out.push_back('-');
      last_dash = true;
    }
  }
  while (!out.empty() && out.back() == '-')
    out.pop_back();
  if (out.empty())
    out = "icon";
  return out;
}

// ── Document counting pumps (s132 m2) ────────────────────────────────
//
// Five sites in MainWindow had open-coded `iterate doc.layers, sum
// children.size()` with `nodes=0` hardcoded — selection / undo / redo /
// doc-active-changed / doc-changed all duplicating the same loop. The
// node-counter in the StatusBar has therefore read "0 nodes" since day
// one because there was no quick recursive walk and nobody wanted to
// inline one at five sites.
//
// Replacing the lot with three pumps:
//   • count_anchors      — recursive over containers
//   • doc_anchor_count   — sum across non-overlay layers
//   • doc_object_count   — top-level object count, mirroring the
//                          existing duplicated loops
//
// Containers that recurse: Compound (multiple sub-paths), Group
// (arbitrary children), ClipGroup (geometric children, ignores the
// clip shape itself — that's not a user-visible "node" in the editing
// sense), Blend (its computed steps are children), Warp (the warped
// content is a child). MarginLayer / GridLayer / Guide are scaffolding
// and don't contribute. Text / Image / Ref / Measurement are leaves
// without anchors.

int count_anchors(const Curvz::SceneNode &n) {
  using T = Curvz::SceneNode::Type;
  switch (n.type) {
  case T::Path:
    return n.path ? (int)n.path->nodes.size() : 0;
  case T::Compound:
  case T::Group:
  case T::ClipGroup:
  case T::Blend:
  case T::Warp: {
    int total = 0;
    for (const auto &c : n.children) {
      if (c)
        total += count_anchors(*c);
    }
    return total;
  }
  default:
    return 0;
  }
}

int doc_anchor_count(const Curvz::CurvzDocument &doc) {
  int total = 0;
  for (const auto &l : doc.layers) {
    if (!l)
      continue;
    // Skip overlay/scaffolding layers — these aren't user content.
    if (l->is_guide_layer())
      continue;
    if (l->is_grid_layer())
      continue;
    if (l->is_margin_layer())
      continue;
    if (l->is_ref_layer())
      continue;
    if (l->is_measure_layer())
      continue;
    for (const auto &c : l->children) {
      if (c)
        total += count_anchors(*c);
    }
  }
  return total;
}

int doc_object_count(const Curvz::CurvzDocument &doc) {
  int total = 0;
  for (const auto &l : doc.layers) {
    if (!l)
      continue;
    if (l->is_guide_layer())
      continue;
    if (l->is_grid_layer())
      continue;
    if (l->is_margin_layer())
      continue;
    if (l->is_ref_layer())
      continue;
    if (l->is_measure_layer())
      continue;
    total += (int)l->children.size();
  }
  return total;
}

// ── normalize_doc_for_target (s292 m3) ───────────────────────────────
// Scale a parsed doc's geometry to fit inside (target_w × target_h),
// uniform-scaled by the longest axis. Reassigns doc.canvas to a Pixel-
// mode CanvasModel at the resulting dst dims so canvas_width() /
// canvas_height() agree with the geometry.
//
// Lifted from import_svg_impl's normalize_to_1000 branch (s292 m3
// refactor — same algorithm, two callers: import_svg_impl for the icon
// workflow, SvgPerformer::perform for the animator fit-to-canvas).
// scale_node matches import_svg_impl's recursion scope exactly: walks
// n.children, scales path coords + handles + text x/y/font-size. Image
// geometry (image_x/y/w/h), Ref geometry (ref_x/y), and composite slots
// (clip_shape, blend_source_a/b, warp_source) are NOT walked — that's
// a pre-existing gap in import_svg_impl that this pump intentionally
// preserves so the convergent-evidence gate is "behaves identically to
// the pre-refactor import path." The slot/Image gap is banked for a
// future focused milestone that fixes both call sites at once.
double normalize_doc_for_target(Curvz::CurvzDocument &doc,
                                int target_w, int target_h) {
  if (target_w <= 0 || target_h <= 0)
    return 1.0;

  double src_w = (double)doc.canvas_width();
  double src_h = (double)doc.canvas_height();
  if (src_w <= 0.0 || src_h <= 0.0)
    return 1.0;

  // Uniform scale by the longest axis — same shape as import_svg_impl's
  // QUALITY/max(src_w,src_h) calculation but generalised to arbitrary
  // target dims rather than the icon-workflow's hardcoded 1000.
  double target_long = (double)std::max(target_w, target_h);
  double src_long    = std::max(src_w, src_h);
  double scale       = target_long / src_long;

  int dst_w = (int)std::round(src_w * scale);
  int dst_h = (int)std::round(src_h * scale);

  // Recursive scaler — lifted verbatim from import_svg_impl. No-op when
  // scale == 1.0 (early-exit on the path-coord loop; text-field updates
  // are arithmetically a no-op at scale 1.0 too, but the branch keeps
  // them cheap).
  std::function<void(Curvz::SceneNode &)> scale_node =
      [&](Curvz::SceneNode &n) {
        if (scale != 1.0 && n.path) {
          for (auto &nd : n.path->nodes) {
            nd.x   = nd.x   * scale;
            nd.y   = nd.y   * scale;
            nd.cx1 = nd.cx1 * scale;
            nd.cy1 = nd.cy1 * scale;
            nd.cx2 = nd.cx2 * scale;
            nd.cy2 = nd.cy2 * scale;
          }
        }
        if (scale != 1.0 && n.type == Curvz::SceneNode::Type::Text) {
          n.text_x         *= scale;
          n.text_y         *= scale;
          n.text_font_size *= scale;
        }
        for (auto &child : n.children)
          if (child) scale_node(*child);
      };

  for (auto &l : doc.layers) {
    if (!l) continue;
    for (auto &child : l->children)
      if (child) scale_node(*child);
  }

  doc.canvas = Curvz::CanvasModel::from_pixels(dst_w, dst_h);

  LOG_INFO("normalize_doc_for_target: src={}x{} -> dst={}x{} "
           "(target={}x{}, scale={:.6f})",
           (int)src_w, (int)src_h, dst_w, dst_h,
           target_w, target_h, scale);

  return scale;
}

// ── find_by_iid (s167 m1) ────────────────────────────────────────────
// Project-level resolver — iterates documents in stack order and asks
// each doc's iid index. The per-doc lookup is the heavy lifting (O(1)
// after a rebuild, O(N) on the first call after a structural mutation);
// this pump is just the "which doc?" loop.
//
// Stops at the first hit because UUIDs are globally unique — a second
// match would be a bug, not a tie to break. Returning early skips the
// rest of the walk in the common case.
//
// Empty iid is treated as "no match" without walking — find_by_iid("")
// hitting every doc would be wasted work for zero useful results.
Curvz::SceneNode *find_by_iid(const Curvz::CurvzProject &proj,
                              const std::string &iid) {
  if (iid.empty())
    return nullptr;
  for (const auto &doc : proj.documents) {
    if (!doc)
      continue;
    if (auto *n = doc->find_by_iid(iid))
      return n;
  }
  return nullptr;
}

// ── remap_text_crossrefs (s352) ──────────────────────────────────────
// Repoint a cloned subtree's iid-keyed text cross-references through an
// old->new iid map. See the header for the contract. Field-driven, not
// type-driven: a node is rewritten iff it actually carries a ref, so the
// walk never needs to know which node types can hold one. Refs whose old
// iid is absent from the map point outside the cloned set and are left
// untouched.
void remap_text_crossrefs(
    Curvz::SceneNode &root,
    const std::unordered_map<std::string, std::string> &iid_map) {
  // text_guide_id — path-text v2 ruler reference (single iid).
  if (!root.text_guide_id.empty()) {
    auto it = iid_map.find(root.text_guide_id);
    if (it != iid_map.end())
      root.text_guide_id = it->second;
  }
  // text_boundary_ids — TBM / container boundary chain (iid list). Remap
  // in place so chain order is preserved.
  for (auto &bid : root.text_boundary_ids) {
    if (bid.empty())
      continue;
    auto it = iid_map.find(bid);
    if (it != iid_map.end())
      bid = it->second;
  }
  for (auto &child : root.children)
    if (child)
      remap_text_crossrefs(*child, iid_map);
}

// ── find_layer_index_by_iid (s171 m1) ────────────────────────────────
// Doc-relative top-level scan. Layers don't appear inside other layers'
// children (the layers vector IS the top-level layer list), so a direct
// O(L) walk is the right shape here — using the iid index would also
// match nested nodes that share a (theoretically impossible) iid, and
// would still need a follow-up "which slot is this in?" walk anyway.
//
// L is the layer count, which is small in practice (typically <20 even
// for complex docs). Linear scan is fine; index caching would be
// premature.
int find_layer_index_by_iid(const Curvz::CurvzDocument &doc,
                            const std::string &iid) {
  if (iid.empty())
    return -1;
  for (int i = 0; i < (int)doc.layers.size(); ++i) {
    if (doc.layers[i] && doc.layers[i]->internal_id == iid)
      return i;
  }
  return -1;
}

// ── find_doc_by_iid (s171 m1) ────────────────────────────────────────
// Walks every doc in the project and asks each one's iid index. First
// hit wins (UUIDs are globally unique by construction). Returns the
// non-owning doc pointer or nullptr.
//
// Why a separate pump from find_by_iid: callers here want the *doc*
// that owns the node, not the node itself. Mutating a layer's parent
// container (insert/erase a peer layer) is a doc-level op even when
// the resolution started from a node-level iid. Splitting these pumps
// keeps each one's intent legible.
Curvz::CurvzDocument *find_doc_by_iid(const Curvz::CurvzProject &proj,
                                      const std::string &iid) {
  if (iid.empty())
    return nullptr;
  for (const auto &doc : proj.documents) {
    if (!doc)
      continue;
    if (doc->find_by_iid(iid))
      return doc.get();
  }
  return nullptr;
}

// ── find_object_parent (s275 m12 — hoisted from LayersPanel.cpp) ─────
// Walks the doc tree to find the immediate parent of `target`. The
// recursion only descends into container types (Group / Compound /
// ClipGroup / Blend / Warp) — there is no other place a SceneNode can
// have children in this codebase. Originally lived in LayersPanel's
// anonymous namespace (s274 m11); promoted here when Canvas became
// the second consumer.
Curvz::SceneNode *find_object_parent(Curvz::CurvzDocument *doc,
                                     Curvz::SceneNode *target) {
  if (!doc || !target)
    return nullptr;
  auto is_container = [](const Curvz::SceneNode *n) {
    return n && (n->type == Curvz::SceneNode::Type::Group ||
                 n->type == Curvz::SceneNode::Type::Compound ||
                 n->type == Curvz::SceneNode::Type::ClipGroup ||
                 n->type == Curvz::SceneNode::Type::Blend ||
                 n->type == Curvz::SceneNode::Type::Warp);
  };
  std::function<Curvz::SceneNode *(Curvz::SceneNode *)> walk =
      [&](Curvz::SceneNode *node) -> Curvz::SceneNode * {
    if (!is_container(node))
      return nullptr;
    for (auto &c : node->children) {
      if (c.get() == target)
        return node;
      if (auto *r = walk(c.get()))
        return r;
    }
    return nullptr;
  };
  for (auto &layer : doc->layers) {
    for (auto &child : layer->children) {
      if (child.get() == target)
        return nullptr; // top-level
      if (auto *r = walk(child.get()))
        return r;
    }
  }
  return nullptr;
}

// ── layer_display_name (s275 m12 — hoisted from LayersPanel.cpp) ─────
// Falls back name → id → "Layer N" so a layer that has neither name
// nor id still renders a non-empty, disambiguated label. Hoisted from
// LayersPanel for canvas-side menu reuse (s275 m12).
std::string layer_display_name(const Curvz::SceneNode &layer, int idx) {
  if (!layer.name.empty())
    return layer.name;
  if (!layer.id.empty())
    return layer.id;
  return "Layer " + std::to_string(idx + 1);
}

// ── is_ordinary_target_layer (s275 m12 — hoisted from LayersPanel.cpp)
// Eligibility predicate for Move-to-layer destinations. Excludes the
// special-layer types (Guide / Grid / Margin / Ref / Measurement —
// see SceneNode::is_special_layer) and any locked layer. Hoisted
// from LayersPanel for canvas-side menu reuse (s275 m12).
bool is_ordinary_target_layer(const Curvz::SceneNode &layer) {
  if (layer.is_special_layer())
    return false;
  if (layer.locked)
    return false;
  return true;
}

// ── iid_breadcrumb (s175 m3) ─────────────────────────────────────────
// User-facing label for an iid. Rendered "<Layer Name> → <Node Name>"
// where the layer name is the top-level container's name and the node
// name is the leaf's. See header docstring for return-value contract.
//
// Resolution path: find_by_iid + find_doc_by_iid give the node and its
// owning doc; from there a per-doc layer walk locates the top-level
// layer whose subtree contains the node. The layer walk does its own
// recursion (rather than reusing the doc's flat iid index) because we
// need the *layer* on the path from root to leaf, not just whether
// the node exists somewhere in the doc — and the index doesn't carry
// that hierarchy info.
//
// Microbenchmark sanity: per-call cost is one doc scan (O(D)) for
// find_doc_by_iid plus one layer-tree walk (O(N) worst case in the
// owning doc). At our scale (D<10, N<1000s) that's microseconds —
// well within budget for an inspector-rebuild label.
std::string iid_breadcrumb(const Curvz::CurvzProject &proj,
                           const std::string &iid) {
  if (iid.empty())
    return "\xE2\x80\x94"; // em dash "—"
  auto *node = find_by_iid(proj, iid);
  auto *doc = find_doc_by_iid(proj, iid);
  if (!node || !doc)
    return "(unresolved)";

  // Find the top-level layer in this doc whose subtree contains node.
  // Walk each layer's tree until we find the iid; the layer at the
  // root of that walk is the breadcrumb's first segment.
  std::function<bool(const Curvz::SceneNode *)> contains =
      [&](const Curvz::SceneNode *n) -> bool {
    if (!n)
      return false;
    if (n->internal_id == iid)
      return true;
    for (const auto &ch : n->children)
      if (contains(ch.get()))
        return true;
    return false;
  };
  for (const auto &layer : doc->layers) {
    if (!layer)
      continue;
    // The layer itself might be the target (rare — iid match on a
    // layer node) or it may contain the target somewhere below.
    if (layer->internal_id == iid)
      return layer->name + " \xE2\x86\x92 " + node->name;
    if (contains(layer.get()))
      return layer->name + " \xE2\x86\x92 " + node->name;
  }
  // Resolved by find_by_iid but not found under any layer — shouldn't
  // happen in practice (every node lives under some layer), but
  // degrade to just the node name rather than crashing or lying.
  return node->name;
}

// ── force_unregister_subtree (s199 m1) ──────────────────────────────
// Lifted from PropertiesPanel::do_clear's inline lambda (s191 m7);
// generalised so dialogs and other transient-widget owners can run
// the same synchronous registry cleanup before their subtree gets
// destroyed at GTK4 idle priority.
//
// Recursive walk over GTK4's get_first_child / get_next_sibling
// linked list. Each Scriptable encountered is force_unregister()ed
// synchronously; its dtor's unregister is idempotent so the
// eventual deferred destruction is safe to double-call.
//
// Null-tolerant by design — callers in close-request handlers may
// be passing in m_window before any guards.
void force_unregister_subtree(Gtk::Widget *root) {
  if (!root)
    return;
  std::function<void(Gtk::Widget *)> walk = [&walk](Gtk::Widget *w) {
    if (!w)
      return;
    if (auto *s = dynamic_cast<curvz::scripting::Scriptable *>(w)) {
      s->force_unregister();
    }
    for (Gtk::Widget *c = w->get_first_child(); c; c = c->get_next_sibling()) {
      walk(c);
    }
  };
  walk(root);
}

// ── trim_heap (s269 m2) ─────────────────────────────────────────────
// See header comment for design notes. glibc-only; no-op elsewhere.
//
// Diagnostic logging on first deployment — once we trust the call
// sites, demote or remove. The interesting numbers are (a) whether
// glibc actually released memory (the boolean return from malloc_trim)
// and (b) how long the walk took (sanity check that we're not paying
// more than a millisecond or two on the close-doc path).
bool trim_heap() {
#ifdef __GLIBC__
  auto t0 = std::chrono::steady_clock::now();
  int released = malloc_trim(0);
  auto t1 = std::chrono::steady_clock::now();
  auto us =
      std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
  LOG_INFO("trim_heap: released={} elapsed={}us", released ? "yes" : "no",
           (long long)us);
  return released != 0;
#else
  return false;
#endif
}

// ── box_blur_argb32 ─────────────────────────────────────────────────
// Three-pass separable box blur on Cairo ARGB32 pixels (premultiplied,
// BGRA byte order on little-endian). One pass is a horizontal row blur
// then a vertical column blur, producing a triangle filter; three passes
// approximate a Gaussian to within ~3% for the radii relevant to drop
// shadows.
//
// Edge handling: clamp-to-edge (pixels outside the surface read as the
// nearest edge pixel). This is the standard choice for shadows because
// it avoids the dark-fringe artefacts of zero-padding.
//
// Implementation note: rather than a naïve O(W * H * R) two-loop sum,
// this uses a sliding-window accumulator that's O(W * H) per pass,
// independent of radius. Each row pass walks the row left-to-right
// maintaining a running sum; on each step add the entering pixel and
// subtract the leaving pixel. Same trick on columns.
void box_blur_argb32(unsigned char *data, int stride, int width, int height,
                     int radius) {
  if (!data || width <= 0 || height <= 0 || radius <= 0)
    return;

  // Working buffer for the column pass (out-of-place to avoid aliasing
  // when stride > width*4). Reused across the three passes.
  std::vector<unsigned char> scratch((size_t)stride * (size_t)height);

  auto clamp = [](int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
  };

  const int kernel = 2 * radius + 1;

  // One pass = horizontal blur (data → scratch) then vertical blur
  // (scratch → data). Three passes ≈ Gaussian.
  for (int pass = 0; pass < 3; ++pass) {
    // ── Horizontal pass: write into scratch ──────────────────────
    for (int y = 0; y < height; ++y) {
      const unsigned char *src_row = data + (size_t)y * stride;
      unsigned char *dst_row = scratch.data() + (size_t)y * stride;

      // Initial window sum: the 'kernel' pixels centred on x=0,
      // with reads outside [0, width) clamped to the edge pixel.
      unsigned int sb = 0, sg = 0, sr = 0, sa = 0;
      for (int k = -radius; k <= radius; ++k) {
        int xi = clamp(k, 0, width - 1);
        const unsigned char *p = src_row + xi * 4;
        sb += p[0];
        sg += p[1];
        sr += p[2];
        sa += p[3];
      }

      for (int x = 0; x < width; ++x) {
        unsigned char *dp = dst_row + x * 4;
        dp[0] = (unsigned char)(sb / kernel);
        dp[1] = (unsigned char)(sg / kernel);
        dp[2] = (unsigned char)(sr / kernel);
        dp[3] = (unsigned char)(sa / kernel);

        // Slide window right by one: add (x+radius+1), drop (x-radius).
        int x_in = clamp(x + radius + 1, 0, width - 1);
        int x_out = clamp(x - radius, 0, width - 1);
        const unsigned char *pin = src_row + x_in * 4;
        const unsigned char *pout = src_row + x_out * 4;
        sb += pin[0];
        sb -= pout[0];
        sg += pin[1];
        sg -= pout[1];
        sr += pin[2];
        sr -= pout[2];
        sa += pin[3];
        sa -= pout[3];
      }
    }

    // ── Vertical pass: read scratch, write data ──────────────────
    for (int x = 0; x < width; ++x) {
      // Initial window sum, vertical.
      unsigned int sb = 0, sg = 0, sr = 0, sa = 0;
      for (int k = -radius; k <= radius; ++k) {
        int yi = clamp(k, 0, height - 1);
        const unsigned char *p = scratch.data() + (size_t)yi * stride + x * 4;
        sb += p[0];
        sg += p[1];
        sr += p[2];
        sa += p[3];
      }

      for (int y = 0; y < height; ++y) {
        unsigned char *dp = data + (size_t)y * stride + x * 4;
        dp[0] = (unsigned char)(sb / kernel);
        dp[1] = (unsigned char)(sg / kernel);
        dp[2] = (unsigned char)(sr / kernel);
        dp[3] = (unsigned char)(sa / kernel);

        int y_in = clamp(y + radius + 1, 0, height - 1);
        int y_out = clamp(y - radius, 0, height - 1);
        const unsigned char *pin =
            scratch.data() + (size_t)y_in * stride + x * 4;
        const unsigned char *pout =
            scratch.data() + (size_t)y_out * stride + x * 4;
        sb += pin[0];
        sb -= pout[0];
        sg += pin[1];
        sg -= pout[1];
        sr += pin[2];
        sr -= pout[2];
        sa += pin[3];
        sa -= pout[3];
      }
    }
  }
}

// ── build_gradient_pattern ──────────────────────────────────────────
// Mirrors Canvas::apply_fill(cr, fill, bbox)'s gradient branch. Endpoints
// stored as 0..1 fractions of the shape's bbox; lerp into doc-space here.
// Empty stops → fully transparent pattern (a transparent solid). Non-
// gradient types → empty RefPtr. See header for parameter semantics.
Cairo::RefPtr<Cairo::Pattern>
build_gradient_pattern(const Curvz::FillStyle &fill, double bbox_x,
                       double bbox_y, double bbox_w, double bbox_h) {
  using namespace Curvz;

  if (fill.type != FillStyle::Type::LinearGradient &&
      fill.type != FillStyle::Type::RadialGradient) {
    return {};
  }

  if (fill.stops.empty()) {
    // Match Canvas: a gradient with no stops paints transparent.
    // Returning a transparent solid lets the caller use this as a
    // drop-in replacement without special-casing.
    auto pat = Cairo::SolidPattern::create_rgba(0, 0, 0, 0);
    return pat;
  }

  // Lerp endpoints from 0..1 into doc coords.
  const double x1 = bbox_x + fill.g_x1 * bbox_w;
  const double y1 = bbox_y + fill.g_y1 * bbox_h;
  const double x2 = bbox_x + fill.g_x2 * bbox_w;
  const double y2 = bbox_y + fill.g_y2 * bbox_h;

  Cairo::RefPtr<Cairo::Gradient> pat;
  if (fill.type == FillStyle::Type::LinearGradient) {
    pat = Cairo::LinearGradient::create(x1, y1, x2, y2);
  } else {
    // Radial: focal at (g_x1,g_y1), centre at (g_x2,g_y2), outer radius
    // is a fraction of the bbox's larger dimension. Same approximation
    // Canvas uses (objectBoundingBox spec calls for sqrt((w²+h²)/2) but
    // the larger-dim approximation is close enough at the visual level
    // and matches user intuition).
    const double R = fill.g_r * std::max(bbox_w, bbox_h);
    pat = Cairo::RadialGradient::create(x1, y1, 0.0, x2, y2, R);
  }

  // Sort defensively in case stops weren't pre-sorted.
  std::vector<GradientStop> sorted = fill.stops;
  std::sort(sorted.begin(), sorted.end(),
            [](const GradientStop &a, const GradientStop &b) {
              return a.offset < b.offset;
            });
  for (const auto &s : sorted) {
    pat->add_color_stop_rgba(s.offset, s.r, s.g, s.b, s.a);
  }

  return pat;
}

// ── cairo_set_source_pixbuf ─────────────────────────────────────────
// See header for design notes. Format conversion in a single pass,
// row-by-row to respect rowstride padding. Endianness assumption:
// little-endian host (BGRA in memory == 0xAARRGGBB as uint32_t). Curvz
// targets aarch64 + x86_64; both are little-endian. If a big-endian
// build is ever needed, this is the one place that changes.
void cairo_set_source_pixbuf(const Cairo::RefPtr<Cairo::Context> &cr,
                             const Glib::RefPtr<Gdk::Pixbuf> &pb, double x,
                             double y) {
  if (!cr || !pb)
    return;
  int w = pb->get_width();
  int h = pb->get_height();
  if (w <= 0 || h <= 0)
    return;

  bool has_alpha = pb->get_has_alpha();
  int n_channels = pb->get_n_channels(); // 3 (RGB) or 4 (RGBA)
  int src_stride = pb->get_rowstride();
  const guint8 *src = pb->get_pixels();
  if (!src)
    return;

  // ARGB32 surface — Cairo allocates with appropriate stride for the
  // platform (multiple of 4 bytes typically). Surface owns its bytes;
  // no manual lifetime juggling beyond the RefPtr.
  auto surf =
      Cairo::ImageSurface::create(Cairo::ImageSurface::Format::ARGB32, w, h);
  surf->flush();
  int dst_stride = surf->get_stride();
  guint8 *dst = surf->get_data();

  // Per-pixel: swap RB, premultiply by alpha. Cairo ARGB32 expects
  // colour channels already multiplied by alpha — straight rendering
  // a pixbuf in without premultiplying produces visible halos at
  // partially-transparent edges (the classic GdkPixbuf-on-Cairo bug).
  for (int row = 0; row < h; ++row) {
    const guint8 *sp = src + row * src_stride;
    guint8 *dp = dst + row * dst_stride;
    for (int col = 0; col < w; ++col) {
      guint8 r = sp[0];
      guint8 g = sp[1];
      guint8 b = sp[2];
      guint8 a = has_alpha ? sp[3] : 0xff;
      if (has_alpha && a != 0xff) {
        // Round-half-up integer premultiply: (c*a + 127) / 255.
        // Equivalent within 1 LSB to the float formula c*(a/255).
        r = static_cast<guint8>((r * a + 127) / 255);
        g = static_cast<guint8>((g * a + 127) / 255);
        b = static_cast<guint8>((b * a + 127) / 255);
      }
      // Little-endian BGRA byte order = ARGB32 in memory.
      dp[0] = b;
      dp[1] = g;
      dp[2] = r;
      dp[3] = a;
      sp += n_channels;
      dp += 4;
    }
  }
  surf->mark_dirty();

  cr->set_source(surf, x, y);
}

// ── draw_hyphen_dash ──────────────────────────────────────────────────
// See header. Paints a '-' just past the end of a hyphen-broken baseline,
// without touching the line's layout (so justify + caret stay correct). The
// trailing x comes from index_to_pos at the end of the line text -- which
// reflects the ACTUAL glyph end under any alignment, including the stretched
// right edge of a justified line -- not pango_layout_get_size (that returns
// the set box width and would push the dash to the margin on a short left-
// aligned line). The dash font copies the line's font description so the
// hyphen matches the run's size/family; colour comes from cr's current source.
void draw_hyphen_dash(const Cairo::RefPtr<Cairo::Context> &cr,
                      PangoLayout *line, double x_start, double base_y) {
  if (!cr || !line)
    return;
  const char *txt = pango_layout_get_text(line);
  const int nb = txt ? (int)std::strlen(txt) : 0;
  PangoRectangle pos;
  pango_layout_index_to_pos(line, nb, &pos);
  const double x_end = x_start + (double)pos.x / (double)PANGO_SCALE;

  PangoLayout *dash = pango_cairo_create_layout(cr->cobj());
  const PangoFontDescription *fd = pango_layout_get_font_description(line);
  if (fd)
    pango_layout_set_font_description(dash, fd);
  pango_layout_set_text(dash, "-", 1);
  const double base_px =
      pango_layout_get_baseline(dash) / (double)PANGO_SCALE;
  cr->move_to(x_end, base_y - base_px);
  pango_cairo_show_layout(cr->cobj(), dash);
  g_object_unref(dash);
}

// ── render_drop_shadow_under ────────────────────────────────────────
// Mirrors Canvas::render_shadow_under but takes its inputs as values
// rather than reading from a SceneNode + Canvas member. Skips the
// canvas-viewport intersect (see header note).
void render_drop_shadow_under(const Cairo::RefPtr<Cairo::Context> &cr,
                              const Cairo::RefPtr<Cairo::Pattern> &host_pat,
                              double host_bbox_x, double host_bbox_y,
                              double host_bbox_w, double host_bbox_h,
                              double blur_doc, double dx_doc, double dy_doc,
                              double color_r, double color_g, double color_b,
                              double color_a, double opacity) {
  if (!host_pat)
    return;
  blur_doc = std::max(0.0, blur_doc);

  // Pad in doc units. blur radius reach + offset push + safety.
  const double pad_doc =
      std::ceil(blur_doc * 2.0) + std::abs(dx_doc) + std::abs(dy_doc) + 4.0;

  const double doc_x0 = host_bbox_x - pad_doc;
  const double doc_y0 = host_bbox_y - pad_doc;
  const double doc_x1 = host_bbox_x + host_bbox_w + pad_doc;
  const double doc_y1 = host_bbox_y + host_bbox_h + pad_doc;

  // Doc rect → device pixel rect via cr's CTM.
  double dx0 = doc_x0, dy0 = doc_y0;
  double dx1 = doc_x1, dy1 = doc_y1;
  cr->user_to_device(dx0, dy0);
  cr->user_to_device(dx1, dy1);
  if (dx1 < dx0)
    std::swap(dx0, dx1);
  if (dy1 < dy0)
    std::swap(dy0, dy1);

  int pix_x = (int)std::floor(dx0);
  int pix_y = (int)std::floor(dy0);
  int pix_w = (int)std::ceil(dx1) - pix_x;
  int pix_h = (int)std::ceil(dy1) - pix_y;
  if (pix_w <= 0 || pix_h <= 0)
    return;

  // CTM scale (doc → device) for blur-radius conversion. Reads the
  // same scale Canvas computes via m_zoom, but generalised: works in
  // any Cairo context (canvas, print page, SVG). Take the X-axis
  // norm of the CTM — uniform scale is the common case; for non-
  // uniform scale this still produces a reasonable radius.
  Cairo::Matrix ctm = cr->get_matrix();
  const double ctm_scale = std::sqrt(ctm.xx * ctm.xx + ctm.yx * ctm.yx);

  // Offscreen ARGB32 (premultiplied) — only format box_blur supports.
  auto surf =
      Cairo::ImageSurface::create(Cairo::Surface::Format::ARGB32, pix_w, pix_h);
  if (!surf)
    return;
  auto sc = Cairo::Context::create(surf);

  // Matrix-correct paint of host_pat into surf: take cr's current CTM
  // and offset its translation column by (-pix_x, -pix_y) so surface
  // pixel (0,0) corresponds to device pixel (pix_x, pix_y).
  Cairo::Matrix m = ctm;
  m.x0 -= pix_x;
  m.y0 -= pix_y;
  sc->set_matrix(m);
  sc->set_source(host_pat);
  sc->paint();
  sc.reset();
  surf->flush();

  // Blur in place. radius=0 = no-op (box_blur handles that).
  const int radius_px = (int)std::round(blur_doc * ctm_scale);
  if (radius_px > 0) {
    box_blur_argb32(surf->get_data(), surf->get_stride(), pix_w, pix_h,
                    radius_px);
    surf->mark_dirty();
  }

  // Shadow offset in device pixels: take (0,0) and (dx,dy) doc-space
  // through the CTM; subtract.
  double off_a_x = 0.0, off_a_y = 0.0;
  double off_b_x = dx_doc, off_b_y = dy_doc;
  cr->user_to_device(off_a_x, off_a_y);
  cr->user_to_device(off_b_x, off_b_y);
  const double off_dx = off_b_x - off_a_x;
  const double off_dy = off_b_y - off_a_y;

  // Final shadow alpha = colour.a × opacity.
  const double final_a = std::max(0.0, std::min(1.0, color_a * opacity));

  cr->save();
  cr->set_identity_matrix();
  cr->set_source_rgba(color_r, color_g, color_b, final_a);
  cr->mask(surf, pix_x + off_dx, pix_y + off_dy);
  cr->restore();
}

// ──────────────────────────────────────────────────────────────────────
// Dialog factory implementation (s125 m2a)
// ──────────────────────────────────────────────────────────────────────
//
// What this file holds: the runtime side of the spec-driven dialog
// system declared in curvz_utils.hpp. The header is the contract; this
// is the only place that knows what GTK widgets implement it.
//
// The implementation has two layers, deliberately separated:
//
//   FIELD LAYER (build_field_widget, extract_value)
//     One pair of operations per field type. build creates the widget
//     for a given FormFieldSpec; extract reads the widget's state back
//     into a FormFieldValue. Each field type touches exactly one arm
//     in each operation. The std::visit on FormFieldSpec / FieldWidget
//     enforces this — if you add a field type and forget to handle it
//     in either operation, the static_assert fires at build time.
//     This is what makes new field types safe to add.
//
//   DIALOG LAYER (build_dialog)
//     The shell. Builds the title row, detail row, optional field
//     grid (delegating to the field layer), button row, and wires
//     dismissal. Knows nothing about specific field types — it just
//     iterates the spec and calls the field layer.
//
// Layered this way, the two extension axes stay independent:
//
//   • Adding a field type   = field layer change only
//   • Changing dialog shape = dialog layer change only
//   • Restyling             = css.hpp change only, never code
//
// Most maintenance edits should land in exactly one of these places.
// If you find yourself touching all three, step back — that usually
// means the layers have leaked into each other.
//
// Layout the dialog layer produces:
//
//   ┌─────────────────────────────────────────┐
//   │ Title                  .curvz-alert-title
//   │ Detail (selectable)    .curvz-alert-detail
//   │ ┌─ field grid (show_form only) ────────┐
//   │ │ Label : Widget                        │   ← built by field layer
//   │ │ Label : Widget                        │
//   │ └───────────────────────────────────────┘
//   │                          [Cancel] [OK] .curvz-alert-buttons
//   └─────────────────────────────────────────┘
//
// Visual treatment of every class above lives in css.hpp under the
// `Curvz alert / confirm / form dialog` section. Don't add equivalent
// inline styling here.
//
// build_dialog parameter cheat-sheet (verbose docs in curvz_utils.hpp):
//   parent          - transient_for + motif inheritance source
//   title           - "" allowed (empty title row collapses out)
//   detail          - "" allowed (no detail row)
//   fields          - empty allowed (no field grid)
//   buttons         - at least one required
//   default_button  - -1 = none
//   cancel_button   - -1 = no cancel-equivalent (Esc/X return -1)
//   on_finished     - fired exactly once on dismissal
namespace {

// ── Field layer ─────────────────────────────────────────────────────
//
// FieldWidget is the runtime mirror of FormFieldSpec. Each arm of the
// spec variant has a corresponding arm here. The spec is what the
// caller hands us; the widget is what we built from it. Holding them
// in parallel variants means build/extract are simple visit walks
// across matching shapes — no maps, no enums, no manual dispatch.
//
// ComboField is the only one that needs more than a raw widget pointer:
// the dropdown holds an integer index, but callers usually want the
// item TEXT, so we cache the items list alongside the dropdown for
// the index→text lookup at extract time.
struct ComboHandle {
  Gtk::DropDown *dropdown = nullptr;
  std::vector<std::string> items;
};

using FieldWidget = std::variant<Gtk::Entry *,       // TextField
                                 Gtk::SpinButton *,  // NumberField
                                 Gtk::CheckButton *, // CheckboxField
                                 ComboHandle>;       // ComboField

// build_field_widget: spec → widget. One arm per FormFieldSpec arm.
// Attaches the widget into `grid` at column 1, row `row` (column 0
// holds the field's label, painted by the dialog layer).
//
// The if-constexpr-else chain is the standard "exhaustive visit" idiom
// in C++17. Each arm handles one type; the trailing else hits
// static_assert with a clear message if a new spec arm slips in
// without a matching builder.
FieldWidget build_field_widget(const curvz::utils::FormFieldSpec &spec,
                               Gtk::Grid *grid, int row) {
  return std::visit(
      [grid, row](const auto &s) -> FieldWidget {
        using T = std::decay_t<decltype(s)>;

        if constexpr (std::is_same_v<T, curvz::utils::TextField>) {
          auto *entry = Gtk::make_managed<Gtk::Entry>();
          curvz::utils::set_name(entry, "dlg_alert_field_text",
                                 "curvz_alert_form_text_field");
          entry->set_text(s.default_text);
          if (!s.placeholder.empty())
            entry->set_placeholder_text(s.placeholder);
          entry->set_hexpand(true);
          entry->set_width_chars(40);
          grid->attach(*entry, 1, row, 1, 1);
          return entry;
        } else if constexpr (std::is_same_v<T, curvz::utils::NumberField>) {
          auto adj = Gtk::Adjustment::create(s.default_value, s.min, s.max,
                                             s.step, s.step * 10.0, 0.0);
          auto *spin = Gtk::make_managed<Gtk::SpinButton>(adj);
          curvz::utils::set_name(spin, "dlg_alert_field_num",
                                 "curvz_alert_form_number_field");
          spin->set_digits(s.decimals);
          spin->set_hexpand(true);
          grid->attach(*spin, 1, row, 1, 1);
          return spin;
        } else if constexpr (std::is_same_v<T, curvz::utils::CheckboxField>) {
          auto *chk = Gtk::make_managed<Gtk::CheckButton>();
          curvz::utils::set_name(chk, "dlg_alert_field_chk",
                                 "curvz_alert_form_checkbox_field");
          chk->set_active(s.default_value);
          chk->set_halign(Gtk::Align::START);
          grid->attach(*chk, 1, row, 1, 1);
          return chk;
        } else if constexpr (std::is_same_v<T, curvz::utils::ComboField>) {
          std::vector<Glib::ustring> items_u;
          items_u.reserve(s.items.size());
          for (const auto &str : s.items)
            items_u.emplace_back(str);
          auto string_list = Gtk::StringList::create(items_u);
          auto *dd = Gtk::make_managed<Gtk::DropDown>(string_list);
          curvz::utils::set_name(dd, "dlg_alert_field_combo",
                                 "curvz_alert_form_combo_field");
          if (s.default_index >= 0 && s.default_index < (int)s.items.size())
            dd->set_selected(s.default_index);
          dd->set_hexpand(true);
          grid->attach(*dd, 1, row, 1, 1);
          return ComboHandle{dd, s.items};
        } else {
          // Compile-time exhaustiveness guard. Adding a new arm to
          // FormFieldSpec without updating this function fails the
          // build here with a clear message.
          static_assert(!sizeof(T *),
                        "build_field_widget: unhandled FormFieldSpec arm. "
                        "Add an `if constexpr` branch for the new type.");
          return FieldWidget{static_cast<Gtk::Entry *>(nullptr)}; // unreachable
        }
      },
      spec);
}

// extract_value: widget → result. The inverse pump to build_field_widget.
// Reads the current state of one field's widget back into a typed
// FormFieldValue. Same exhaustive-visit shape — every FieldWidget arm
// must have a corresponding handler, enforced at compile time.
//
// Note that this reads CURRENT state, not initial state. By the time
// the user has picked a button, they may have edited the field; this
// is what produces the "what the user typed" in the result map.
curvz::utils::FormFieldValue extract_value(const FieldWidget &fw) {
  return std::visit(
      [](const auto &w) -> curvz::utils::FormFieldValue {
        using T = std::decay_t<decltype(w)>;
        curvz::utils::FormFieldValue v;
        if constexpr (std::is_same_v<T, Gtk::Entry *>) {
          v.value = w ? std::string(w->get_text()) : std::string{};
        } else if constexpr (std::is_same_v<T, Gtk::SpinButton *>) {
          v.value = w ? w->get_value() : 0.0;
        } else if constexpr (std::is_same_v<T, Gtk::CheckButton *>) {
          v.value = w ? w->get_active() : false;
        } else if constexpr (std::is_same_v<T, ComboHandle>) {
          int idx = w.dropdown ? (int)w.dropdown->get_selected() : 0;
          v.value = idx;
          if (idx >= 0 && idx < (int)w.items.size())
            v.combo_item = w.items[idx];
        } else {
          static_assert(!sizeof(T *),
                        "extract_value: unhandled FieldWidget arm. "
                        "Add an `if constexpr` branch for the new type.");
        }
        return v;
      },
      fw);
}

// ── Dialog layer ────────────────────────────────────────────────────
//
// The shell that delegates to the field layer. Knows about title,
// detail, button row, dismissal — never about specific field types.

// ── build_dialog: lifecycle rests on a single ownership convention ───
//
// The dialog owns itself. There is no caller-held handle, no scoped
// guard, no manual close. The lifecycle is:
//
//   present()                 → window appears
//   user picks button OR Esc OR X → dlg->close() → signal_hide fires
//   signal_hide               → fire callback once → delete dlg
//
// Three things follow from this convention, all worth knowing if you
// edit this function:
//
// 1. `dlg` is heap-allocated and never owned by a smart pointer. Its
//    lifetime is bounded entirely by signal_hide. Any lambda capturing
//    `dlg` may call dlg->close(), but must NOT delete and must NOT
//    touch `dlg` after close() returns. The hide handler is the only
//    site that deletes.
//
// 2. The callback fires EXACTLY ONCE, on hide. We use a `fired` latch
//    not because hide can fire twice (it can't), but because hide
//    needs to distinguish "user picked a button" (latch true → use
//    captured index) from "user dismissed via X / Esc" (latch false
//    → fall back to cancel_button index).
//
// 3. All state the callback needs must be captured by VALUE in lambdas
//    that outlive build_dialog's stack frame. The function parameters
//    `fields` and friends will be gone by the time hide fires. We
//    extract field ids into a value-captured vector for exactly this
//    reason. Any new state the callback needs to see must be similarly
//    arranged or it will dangle.
//
// The reward for following this convention is that callsites never
// have to think about dialog lifetime. Call show_alert / show_confirm
// / show_form, optionally pass a callback, and forget. The dialog
// cleans itself up.
void build_dialog(
    Gtk::Window &parent, const std::string &title, const std::string &detail,
    const std::vector<curvz::utils::FormField> &fields,
    const std::vector<std::string> &buttons, int default_button,
    int cancel_button,
    std::function<
        void(int, const std::map<std::string, curvz::utils::FormFieldValue> &)>
        on_finished) {
  auto *dlg = new Gtk::Window();
  curvz::utils::set_name(dlg, "dlg_curvz_alert", "curvz_alert_dialog_root");
  dlg->set_title(title.empty() ? "Curvz" : title);
  dlg->set_transient_for(parent);
  curvz::utils::apply_motif_class_from_parent(*dlg, parent);
  dlg->set_modal(true);
  dlg->set_resizable(false);
  dlg->add_css_class("curvz-alert");

  auto *outer = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 0);
  outer->set_margin(16);

  // Title row.
  if (!title.empty()) {
    auto *lbl_title = Gtk::make_managed<Gtk::Label>(title);
    lbl_title->set_halign(Gtk::Align::START);
    lbl_title->set_xalign(0.0f);
    lbl_title->set_wrap(true);
    lbl_title->set_max_width_chars(60);
    lbl_title->add_css_class("curvz-alert-title");
    curvz::utils::set_name(lbl_title, "dlg_alert_title",
                           "curvz_alert_title_label");
    outer->append(*lbl_title);
  }

  // Detail row — selectable Label. Was a read-only Gtk::Entry (lesson
  // from m1j), but a focusable Entry with set_editable(false) bells
  // on every edit-attempt key (printable chars, Backspace, Delete,
  // Ctrl+V) — that was the source of the s125 m2b beep storm. A
  // Label with set_selectable(true) gives us copy/select-all behaviour
  // without claiming editable-widget semantics.
  //
  // set_can_focus(false) keeps the label out of the focus chain so
  // the default button gets the natural initial focus (visual cue
  // for "the safe action"). Mouse-drag selection still works on a
  // non-focusable selectable label; only keyboard selection requires
  // focus, which our users don't need on a static detail blurb.
  if (!detail.empty()) {
    auto *lbl_detail = Gtk::make_managed<Gtk::Label>(detail);
    lbl_detail->set_selectable(true);
    lbl_detail->set_can_focus(false);
    lbl_detail->set_focusable(false);
    lbl_detail->set_halign(Gtk::Align::START);
    lbl_detail->set_xalign(0.0f);
    lbl_detail->set_wrap(true);
    lbl_detail->set_max_width_chars(60);
    lbl_detail->add_css_class("curvz-alert-detail");
    curvz::utils::set_name(lbl_detail, "dlg_alert_detail",
                           "curvz_alert_detail_label");
    outer->append(*lbl_detail);
  }

  // Field grid — only when show_form is in play. Builds widgets per
  // field type and stashes them in the same order as the input vector
  // so the result map can be assembled on button click.
  auto field_widgets = std::make_shared<std::vector<FieldWidget>>();
  field_widgets->reserve(fields.size());

  if (!fields.empty()) {
    auto *grid = Gtk::make_managed<Gtk::Grid>();
    grid->set_row_spacing(8);
    grid->set_column_spacing(12);
    grid->add_css_class("curvz-alert-fields");

    int row = 0;
    for (const auto &f : fields) {
      // Label column.
      auto *lbl = Gtk::make_managed<Gtk::Label>(f.label);
      lbl->set_halign(Gtk::Align::END);
      lbl->set_valign(Gtk::Align::CENTER);
      lbl->add_css_class("dim-label");
      grid->attach(*lbl, 0, row, 1, 1);

      // Widget column. One arm per FormFieldSpec variant lives in
      // build_field_widget; adding a new field type means adding
      // an arm there and in extract_value (below). Compiler enforces
      // exhaustiveness via the static_assert in each visit.
      field_widgets->push_back(build_field_widget(f.spec, grid, row));
      ++row;
    }

    outer->append(*grid);
  }

  // Button row — right-aligned, visually separated from the body.
  auto *btn_row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
  btn_row->set_halign(Gtk::Align::END);
  btn_row->set_margin_top(12);
  btn_row->add_css_class("curvz-alert-buttons");

  // Capture only the field ids (by value) for the result-map keys.
  // The full `fields` vector is a parameter — referencing it from the
  // signal_hide lambda would dangle, since signal_hide fires after
  // build_dialog has returned and `fields` is gone.
  std::vector<std::string> field_ids;
  field_ids.reserve(fields.size());
  for (const auto &f : fields)
    field_ids.push_back(f.id);

  // Helper to gather field values once a button is clicked. Each
  // widget handle knows its own type via the FieldWidget variant —
  // extract_value does a std::visit and produces the right
  // FormFieldValue. Adding a new field type only requires adding an
  // arm to extract_value, not editing this site.
  auto collect_values = [field_widgets, field_ids]() {
    std::map<std::string, curvz::utils::FormFieldValue> result;
    for (size_t i = 0; i < field_widgets->size(); ++i) {
      result[field_ids[i]] = extract_value((*field_widgets)[i]);
    }
    return result;
  };

  // Track which button (if any) the user picked. Esc/X dispatch the
  // cancel button; if the user picks one, they all skip the cancel
  // dispatch on hide. Wrapping in a shared_ptr means the lambdas can
  // capture it by value and still mutate.
  auto chosen = std::make_shared<int>(-1);
  auto fired = std::make_shared<bool>(false);

  Gtk::Button *default_btn_ptr = nullptr;
  for (size_t i = 0; i < buttons.size(); ++i) {
    auto *btn = Gtk::make_managed<Gtk::Button>(buttons[i]);
    // Per-button names use a literal abbrev so widget_names_sync's
    // regex (which only harvests string-literal arguments) catches
    // it. Inspector disambiguates buttons within one dialog by
    // position in the tree + the CSS classes added below.
    curvz::utils::set_name(btn, "dlg_alert_btn", "curvz_alert_dialog_button");
    const int idx = (int)i;
    if ((int)i == default_button) {
      btn->add_css_class("suggested-action");
      btn->add_css_class("curvz-alert-default");
      default_btn_ptr = btn;
    }
    if ((int)i == cancel_button) {
      btn->add_css_class("destructive-action");
      btn->add_css_class("curvz-alert-cancel");
    }
    btn->signal_clicked().connect([dlg, chosen, fired, idx]() {
      LOG_INFO("build_dialog: button-click idx={}", idx);
      *chosen = idx;
      *fired = true;
      dlg->close();
    });
    btn_row->append(*btn);
  }
  outer->append(*btn_row);
  dlg->set_child(*outer);

  // Esc → cancel_button (if defined), otherwise -1. GTK4 doesn't bind
  // Esc on transient windows by default — wire it explicitly. Bubble
  // phase: focused widgets get first crack at every key; we only
  // see what they declined. Esc isn't claimed by Entry/SpinButton/
  // CheckButton/DropDown, so it bubbles up here.
  auto key_ctrl = Gtk::EventControllerKey::create();
  key_ctrl->set_propagation_phase(Gtk::PropagationPhase::BUBBLE);
  key_ctrl->signal_key_pressed().connect(
      [dlg, chosen, fired, cancel_button](guint keyval, guint,
                                          Gdk::ModifierType) -> bool {
        if (keyval == GDK_KEY_Escape) {
          *chosen = cancel_button; // -1 if no cancel button
          *fired = true;
          dlg->close();
          return true; // claimed
        }
        return false; // let other handlers / window machinery see it
      },
      false);
  dlg->add_controller(key_ctrl);

  // Default button activates on Enter (suggested-action convention).
  if (default_btn_ptr) {
    default_btn_ptr->set_receives_default(true);
    dlg->set_default_widget(*default_btn_ptr);
  }

  // On close-request: invoke callback with the result, then delete.
  //
  // We listen on close_request rather than signal_hide because GTK4's
  // Window::close() can destroy the window directly without emitting
  // signal_hide — observed when this dialog is stacked on top of an
  // already-modal parent (e.g. an Export dialog presenting a Replace
  // confirm). signal_hide never fired in that case and the user's
  // callback was orphaned. close_request is the canonical "the window
  // is going away" hook in GTK4 and fires for button-driven close(),
  // X-button click, and Esc-driven close uniformly.
  //
  // Latch with `fired` so we don't double-invoke if both close_request
  // and signal_hide somehow fire for the same close.
  auto cb_fired = std::make_shared<bool>(false);
  dlg->signal_close_request().connect(
      [dlg, chosen, fired, cancel_button, on_finished, collect_values,
       cb_fired]() {
        if (*cb_fired)
          return false; // already handled — let close proceed
        *cb_fired = true;
        LOG_INFO("build_dialog: close_request fired={} chosen={}", *fired,
                 *chosen);
        if (!*fired) {
          // X-button / Esc path — treat as cancel.
          *chosen = cancel_button;
        }
        // Collect form field values BEFORE delete, since collect_values
        // dereferences the captured widget pointers.
        auto values = collect_values();
        LOG_INFO("build_dialog: invoking on_finished with chosen={}", *chosen);
        on_finished(*chosen, values);
        // Queue delete on idle so we return from this signal handler
        // first — deleting the window from inside its own close_request
        // is a use-after-free hazard.
        Glib::signal_idle().connect_once([dlg]() { delete dlg; });
        return false; // allow close to proceed
      },
      /*after=*/false);

  // Initial focus on the default button. Set BEFORE present() so GTK
  // resolves it during the first focus-traversal pass, after layout
  // settles — no idle defer, no race with selectable-label focus
  // claims. Pairing this with set_focusable(false) on the detail
  // Label (above) keeps the focus chain clean: button gets focus
  // first, Tab cycles through form fields, Esc closes.
  if (default_btn_ptr) {
    dlg->set_focus(*default_btn_ptr);
  }

  dlg->present();
}

} // anonymous namespace

void show_alert(Gtk::Window &parent, const std::string &title,
                const std::string &detail) {
  build_dialog(parent, title, detail, /*fields=*/{}, /*buttons=*/{"OK"},
               /*default=*/0, /*cancel=*/0,
               [](int, const std::map<std::string, FormFieldValue> &) {
                 // Fire-and-forget — caller doesn't care about result.
               });
}

void show_confirm(Gtk::Window &parent, const std::string &title,
                  const std::string &detail,
                  const std::vector<std::string> &buttons, int default_button,
                  int cancel_button, std::function<void(int)> callback) {
  build_dialog(
      parent, title, detail, /*fields=*/{}, buttons, default_button,
      cancel_button,
      [callback](int idx, const std::map<std::string, FormFieldValue> &) {
        callback(idx);
      });
}

void show_form(
    Gtk::Window &parent, const std::string &title, const std::string &detail,
    const std::vector<FormField> &fields,
    const std::vector<std::string> &buttons, int default_button,
    int cancel_button,
    std::function<void(int, const std::map<std::string, FormFieldValue> &)>
        callback) {
  build_dialog(parent, title, detail, fields, buttons, default_button,
               cancel_button, std::move(callback));
}

// ── make_path_override_row ────────────────────────────────────────────
// s145 m4 — single helper for path-override pref rows. The four
// path-override prefs (library, templates, log, custom CSS) all share
// this exact shape: label + Entry (current value, placeholder = default)
// + Browse + Reset.
//
// Async lifetime note: the FileDialog is created locally and captured
// by value into the callback lambda. The capture extends its lifetime
// past the create_file/select_folder return. Same idiom as the
// existing on_open / on_import_svg sites in MainWindow.cpp; works
// because Glib::RefPtr is shared-ownership and the dialog's GTK
// internals keep it alive while the dialog is showing.
//
// (FileDialog is NOT subject to the ColorDialog member-RefPtr rule
// from s139 m1 — that rule is specific to ColorDialog's lifetime
// quirk. Lambda-capture is the canonical FileDialog idiom.)
Gtk::Widget *
make_path_override_row(const char *label_text, const std::string &current_value,
                       const std::string &default_path, const char *tooltip,
                       bool pick_folder, Gtk::Window *dialog_parent,
                       std::function<void(const std::string &)> on_commit) {

  auto *row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL);
  row->add_css_class("prop-row");
  row->set_spacing(6);
  row->set_margin_start(6);
  row->set_margin_end(6);
  row->set_margin_top(2);
  row->set_margin_bottom(2);

  auto *key = Gtk::make_managed<Gtk::Label>(label_text);
  key->add_css_class("prop-lbl");
  key->set_xalign(0.0f);
  row->append(*key);

  auto *entry = Gtk::make_managed<Gtk::Entry>();
  entry->set_text(current_value);
  entry->set_placeholder_text(default_path);
  entry->set_hexpand(true);
  if (tooltip && *tooltip)
    entry->set_tooltip_text(tooltip);
  row->append(*entry);

  auto *browse = Gtk::make_managed<Gtk::Button>("Browse…");
  browse->set_valign(Gtk::Align::CENTER);
  browse->set_tooltip_text(pick_folder ? "Browse for a folder"
                                       : "Browse for a file");
  row->append(*browse);

  auto *reset = Gtk::make_managed<Gtk::Button>("Reset");
  reset->set_valign(Gtk::Align::CENTER);
  reset->set_tooltip_text("Clear the override and use the default path");
  row->append(*reset);

  // Commit on Enter / focus loss. Both routes funnel through here so
  // the trim-and-store contract in AppPreferences setters does the
  // actual normalisation; this layer is a dumb pass-through.
  auto commit = [entry, on_commit]() { on_commit(entry->get_text()); };
  entry->signal_activate().connect(commit);
  auto focus = Gtk::EventControllerFocus::create();
  focus->signal_leave().connect(commit);
  entry->add_controller(focus);

  // Browse — async FileDialog, write result back into Entry then
  // commit. The pick_folder flag picks select_folder vs open. If
  // the user cancels, no commit happens (Entry stays as-is).
  browse->signal_clicked().connect([dialog_parent, pick_folder, entry,
                                    on_commit, default_path]() {
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title(pick_folder ? "Choose folder" : "Choose file");

    // Initial folder: prefer the current Entry value's parent if
    // it exists; else the default path's parent; else nothing.
    std::string seed;
    const std::string entry_text = entry->get_text();
    if (!entry_text.empty())
      seed = entry_text;
    else if (!default_path.empty())
      seed = default_path;
    if (!seed.empty()) {
      try {
        namespace fs = std::filesystem;
        fs::path p(seed);
        fs::path init = pick_folder ? p : p.parent_path();
        if (!init.empty() && fs::exists(init)) {
          dialog->set_initial_folder(Gio::File::create_for_path(init.string()));
        }
      } catch (...) {
      }
    }

    auto handler = [dialog, entry, on_commit,
                    pick_folder](Glib::RefPtr<Gio::AsyncResult> &result) {
      try {
        auto file = pick_folder ? dialog->select_folder_finish(result)
                                : dialog->open_finish(result);
        if (!file)
          return;
        const std::string path = file->get_path();
        // Defensive: PropertiesPanel rebuilds on every
        // selection change. If the row was destroyed
        // between Browse-click and dialog-confirm, the
        // managed Entry is gone. Detect by checking the
        // widget is still parented into a tree. If it
        // isn't, we still call on_commit — the
        // AppPreferences setter is a singleton, always
        // valid — but skip the Entry write.
        if (entry->get_parent() != nullptr) {
          entry->set_text(path);
        }
        on_commit(path);
      } catch (...) {
        // User cancelled or platform error — nothing to do.
      }
    };

    if (pick_folder) {
      if (dialog_parent)
        dialog->select_folder(*dialog_parent, handler);
      // else: no-op — dialog_parent is required for FileDialog
      // in this codebase (no precedent for the no-parent overload).
      // PropertiesPanel always has a parent window available.
    } else {
      if (dialog_parent)
        dialog->open(*dialog_parent, handler);
    }
  });

  // Reset — clear and commit empty.
  reset->signal_clicked().connect([entry, on_commit]() {
    entry->set_text("");
    on_commit("");
  });

  return row;
}

// ── Warp envelope presets ───────────────────────────────────────────────
//
// s146 m2: lifted from WarpDialog.cpp's anonymous namespace. See the
// header for design notes.
//
// Anonymous-helper namespace below scopes the build_* helpers to this
// translation unit. Only generate_warp_preset and the warp_presets
// metadata API are exposed.
namespace {

using ::Curvz::BezierNode;
using ::Curvz::PathData;

// Helper to build a single anchor with colinear handles at distance dx
// left and right. Produces a straight-segment cubic.
BezierNode mk_straight(double x, double y, double dx_in, double dx_out) {
  BezierNode n;
  n.x = x;
  n.y = y;
  n.cx1 = x - dx_in;
  n.cy1 = y;
  n.cx2 = x + dx_out;
  n.cy2 = y;
  n.type = BezierNode::Type::Smooth;
  return n;
}

// Build a flat (straight horizontal) envelope at y=fixed_y across
// [bx, bx+bw] with `count` evenly-spaced anchors.
PathData build_flat(double bx, double bw, double fixed_y, int count) {
  PathData pd;
  pd.closed = false;
  if (count < 2)
    count = 2;
  if (count > 4)
    count = 4;
  double seg_span = bw / (count - 1);
  double h = seg_span / 3.0;
  for (int i = 0; i < count; ++i) {
    double x = bx + (bw * i) / (count - 1);
    double dx_in = (i == 0) ? 0.0 : h;
    double dx_out = (i == count - 1) ? 0.0 : h;
    pd.nodes.push_back(mk_straight(x, fixed_y, dx_in, dx_out));
  }
  return pd;
}

// Build an arced envelope: `count` anchors along the base y, with the
// interior (non-endpoint) anchors displaced vertically by `amplitude`
// (+ = down in Y-down, - = up). count==2 returns flat (no arc possible).
PathData build_arc(double bx, double bw, double base_y, double amplitude,
                   int count) {
  if (count <= 2)
    return build_flat(bx, bw, base_y, count);
  PathData pd;
  pd.closed = false;
  if (count > 4)
    count = 4;
  double seg_span = bw / (count - 1);
  double h = seg_span / 3.0;
  for (int i = 0; i < count; ++i) {
    double x = bx + (bw * i) / (count - 1);
    bool interior = (i != 0 && i != count - 1);
    double y = interior ? (base_y + amplitude) : base_y;
    BezierNode n;
    n.x = x;
    n.y = y;
    n.cx1 = (i == 0) ? x : (x - h);
    n.cy1 = y;
    n.cx2 = (i == count - 1) ? x : (x + h);
    n.cy2 = y;
    n.type = BezierNode::Type::Smooth;
    pd.nodes.push_back(n);
  }
  return pd;
}

// Build a perspective-trapezoidal envelope side: straight-line top or
// bottom, but with x-span reduced by inset_factor on each end.
PathData build_trapezoid_side(double bx, double bw, double fixed_y,
                              double inset_factor, int count) {
  double inset = bw * inset_factor * 0.5;
  return build_flat(bx + inset, bw - 2.0 * inset, fixed_y, count);
}

// Build a wavy envelope using alternating vertical displacement.
// Endpoints stay on base; interior anchors alternate +amp/-amp.
// count<=2 falls back to flat (single segment can't wave).
PathData build_wave(double bx, double bw, double base_y, double amplitude,
                    int count) {
  if (count <= 2)
    return build_flat(bx, bw, base_y, count);
  PathData pd;
  pd.closed = false;
  if (count > 4)
    count = 4;
  double seg_span = bw / (count - 1);
  double h = seg_span / 3.0;
  for (int i = 0; i < count; ++i) {
    double x = bx + (bw * i) / (count - 1);
    bool interior = (i != 0 && i != count - 1);
    double y = base_y;
    if (interior) {
      int interior_idx = i - 1;
      y = base_y + ((interior_idx % 2 == 0) ? amplitude : -amplitude);
    }
    BezierNode n;
    n.x = x;
    n.y = y;
    n.cx1 = (i == 0) ? x : (x - h);
    n.cy1 = y;
    n.cx2 = (i == count - 1) ? x : (x + h);
    n.cy2 = y;
    n.type = BezierNode::Type::Smooth;
    pd.nodes.push_back(n);
  }
  return pd;
}

} // anonymous namespace

namespace warp_presets {

const char *const *preset_names() {
  static const char *names[PRESET_COUNT] = {
      "Flat",    "Arc Up",           "Arc Down",        "Bulge",
      "Squeeze", "Perspective Near", "Perspective Far", "Wave"};
  return names;
}

bool requires_three_anchors(int preset_idx) {
  // s155: Arc Up / Down / Bulge / Squeeze need an interior anchor to
  // bend — build_arc bails to build_flat when count <= 2 because
  // there's no interior point to displace. Auto-bumping count to 3
  // (same way Wave already does) makes these presets actually visible
  // when picked at count=2 default. Without the bump, the envelope
  // generates as flat and the warp looks unchanged.
  return preset_idx == ARC_UP || preset_idx == ARC_DOWN ||
         preset_idx == BULGE || preset_idx == SQUEEZE || preset_idx == WAVE;
}

} // namespace warp_presets

void generate_warp_preset(int preset_idx, double bx, double by, double bw,
                          double bh, int top_count, int bot_count,
                          ::Curvz::PathData &top_env,
                          ::Curvz::PathData &bot_env) {
  double y_top = by;         // smaller y (up in Y-down)
  double y_bottom = by + bh; // larger y (down in Y-down)
  double amp = bh * 0.25;    // 25% bbox height as arc amplitude
  double insetF = 0.30;      // 30% side-inset for perspective

  using namespace warp_presets;
  switch (preset_idx) {
  case FLAT:
  default:
    top_env = build_flat(bx, bw, y_top, top_count);
    bot_env = build_flat(bx, bw, y_bottom, bot_count);
    break;
  case ARC_UP:
    // Top curves up (smaller y), bottom straight
    top_env = build_arc(bx, bw, y_top, -amp, top_count);
    bot_env = build_flat(bx, bw, y_bottom, bot_count);
    break;
  case ARC_DOWN:
    // Top straight, bottom curves down (larger y)
    top_env = build_flat(bx, bw, y_top, top_count);
    bot_env = build_arc(bx, bw, y_bottom, +amp, bot_count);
    break;
  case BULGE:
    // Top curves up, bottom curves down → balloon
    top_env = build_arc(bx, bw, y_top, -amp, top_count);
    bot_env = build_arc(bx, bw, y_bottom, +amp, bot_count);
    break;
  case SQUEEZE:
    // Top curves down, bottom curves up → pinch
    top_env = build_arc(bx, bw, y_top, +amp, top_count);
    bot_env = build_arc(bx, bw, y_bottom, -amp, bot_count);
    break;
  case PERSPECTIVE_NEAR:
    // Top narrower than bottom (wide base, vanishing top)
    top_env = build_trapezoid_side(bx, bw, y_top, insetF, top_count);
    bot_env = build_flat(bx, bw, y_bottom, bot_count);
    break;
  case PERSPECTIVE_FAR:
    // Bottom narrower than top
    top_env = build_flat(bx, bw, y_top, top_count);
    bot_env = build_trapezoid_side(bx, bw, y_bottom, insetF, bot_count);
    break;
  case WAVE:
    // Both curves wave — requires count >= 3 to look like anything
    top_env = build_wave(bx, bw, y_top, -amp * 0.6, top_count);
    bot_env = build_wave(bx, bw, y_bottom, +amp * 0.6, bot_count);
    break;
  }
}

// ── SVG path d-string pump (s236 m1) ─────────────────────────────────────
//
// See curvz_utils.hpp's "SVG path d-string pump" section for the scope-
// of-promotion notes and the contract.

// Bridge declaration: SvgParser.cpp's parse_path_d is file-static and
// stays there for now (full lift deferred; see header note). m1 adds
// a non-static wrapper in SvgParser.cpp with this signature, and the
// pump body below calls through to it. The wrapper lives in Curvz::
// namespace because SvgParser's other public surface does — matches
// the parser's existing externally-visible-symbol convention.

} // namespace curvz::utils

namespace Curvz {
// Forward decl of the wrapper SvgParser.cpp exposes for the m1 pump.
// Defined alongside the file-static parse_path_d in SvgParser.cpp;
// the wrapper is a one-line thunk into the existing parser body.
PathData parse_path_d_bridge(const std::string &d);
} // namespace Curvz

namespace curvz::utils {

::Curvz::PathData svg_d_to_path_data(const std::string &d) {
  // Empty input is the documented "freshly-minted Path" shape —
  // zero nodes, closed == false. The bridge handles this defensively
  // too, but short-circuiting here saves a function call.
  if (d.empty())
    return ::Curvz::PathData{};
  return ::Curvz::parse_path_d_bridge(d);
}

// fmt2 — two-decimal-place formatting. Matches SvgWriter's fmt2 helper
// so re-emitted d-strings are byte-identical between save-via-writer
// and round-trip-via-script paths. File-local because no other pump
// needs this format today; promote if a second caller appears.
static std::string fmt2_path_d(double v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.2f", v);
  return buf;
}

std::string path_data_to_svg_d(const ::Curvz::PathData &pd) {
  // Empty PathData → empty string. The two-byte "M " prefix is never
  // emitted on an empty path; downstream consumers (renderer, file
  // writer) treat the empty string as "no geometry" without parsing.
  if (pd.nodes.empty())
    return std::string{};

  // Lifted verbatim from SvgWriter.cpp's two inline emitters (lines
  // 596-622 in the compound branch and 798-819 in the single-path
  // branch — both were byte-for-byte identical modulo whitespace).
  // Algorithm: moveto the first anchor; for each consecutive pair
  // (i, i+1), emit L if both flanking handles degenerate to anchors
  // (straight segment), else C with both control points; closed
  // paths terminate with Z.
  std::ostringstream d;
  d << "M " << fmt2_path_d(pd.nodes[0].x) << " " << fmt2_path_d(pd.nodes[0].y);

  int n = (int)pd.nodes.size();
  int segs = pd.closed ? n : n - 1;
  for (int i = 0; i < segs; ++i) {
    const ::Curvz::BezierNode &a = pd.nodes[i];
    const ::Curvz::BezierNode &b = pd.nodes[(i + 1) % n];
    bool a_degen =
        (std::abs(a.cx2 - a.x) < 1e-6 && std::abs(a.cy2 - a.y) < 1e-6);
    bool b_degen =
        (std::abs(b.cx1 - b.x) < 1e-6 && std::abs(b.cy1 - b.y) < 1e-6);
    if (a_degen && b_degen) {
      d << " L " << fmt2_path_d(b.x) << " " << fmt2_path_d(b.y);
    } else {
      d << " C " << fmt2_path_d(a.cx2) << " " << fmt2_path_d(a.cy2) << " "
        << fmt2_path_d(b.cx1) << " " << fmt2_path_d(b.cy1) << " "
        << fmt2_path_d(b.x) << " " << fmt2_path_d(b.y);
    }
  }
  if (pd.closed)
    d << " Z";

  return d.str();
}

// ── path_data_user_to_doc / path_data_doc_to_user (s237 m1) ──────────────
//
// Bidirectional Y-flip walker on PathData. The script speaks user-space
// (Y-up, origin at bottom-left of artboard); the engine stores in
// doc-space (Y-down, origin at top-left). canvas_h is the artboard
// height — the per-doc constant that anchors the flip.
//
// Both pumps walk every BezierNode in pd.nodes and flip Y on:
//   - the anchor       (x,   y)
//   - the in-handle    (cx1, cy1)
//   - the out-handle   (cx2, cy2)
// X is untouched. node_sets are NOT walked — they store parametric
// describers (cx, cy, radius, angle_offset) that index into the same
// nodes vector; flipping the anchor positions covers what the user
// sees. (If a future NodeSet kind stores absolute Y in its params,
// that case is its own ripening — for now Rect / Ellipse / Star /
// Polygon carry cx and cy which are anchor-equivalent and flipped
// implicitly by the constraint regenerating from flipped anchors.
// The smoke doesn't exercise NodeSet-shaped paths; if a regression
// surfaces, the fix is here.)
//
// Mathematically, Y-flip is its own inverse (canvas_h - (canvas_h - y) = y),
// so the two functions are structurally identical operations. Two
// names exist to document intent at call sites — `user_to_doc` after
// a parse, `doc_to_user` before an emit. A reader of
// ObjectsScriptable.cpp shouldn't have to think "wait, which direction
// is this?"; the name says it.
//
// CoordSpace is the canonical Y-flip seam. The "(canvas_height - y)
// appears nowhere else in the codebase" rule from CoordSpace.hpp
// continues to hold — these pumps construct a CoordSpace and route
// every flip through its `to_doc_y` / `to_user_y` methods. No new
// open-coded Y-flip arithmetic is introduced.
//
// Pure on the input. No I/O. Safe to call from any thread.

void path_data_user_to_doc(::Curvz::PathData &pd, double canvas_h) {
  ::Curvz::CoordSpace cs{canvas_h};
  for (auto &n : pd.nodes) {
    n.y = cs.to_doc_y(n.y);
    n.cy1 = cs.to_doc_y(n.cy1);
    n.cy2 = cs.to_doc_y(n.cy2);
  }
}

void path_data_doc_to_user(::Curvz::PathData &pd, double canvas_h) {
  ::Curvz::CoordSpace cs{canvas_h};
  for (auto &n : pd.nodes) {
    n.y = cs.to_user_y(n.y);
    n.cy1 = cs.to_user_y(n.cy1);
    n.cy2 = cs.to_user_y(n.cy2);
  }
}

// ── SVG fill-attribute pump pair (s238 m1) ───────────────────────────
//
// Mirrors SvgParser.cpp::parse_fill and SvgWriter.cpp::fill_attr on
// the four context-free types. The gradient (url(#...)) and the
// SwatchRef-id sidecar branches are deliberately omitted — they
// require a parse-time defs table / a write-time collector pointer
// that the script-side seam doesn't carry. The fall-through is
// CurrentColor (matches SvgParser's safe-default for unknown tokens);
// the gradient emit side falls back to first-stop hex (matches
// SvgWriter when g_grad_collector is absent).
//
// The 19-name common subset is the same one SvgParser carries —
// black/white/red/green/blue/yellow/cyan/magenta/orange/purple/grey/
// gray/silver/navy/teal/maroon/lime/aqua/fuchsia/olive. Anything
// outside falls through to CurrentColor rather than failing — the
// script-side seam stays permissive.
//
// Pure on the input. No I/O. Safe to call from any thread.

namespace {

// Common 19-name subset. Kept in sync with SvgParser.cpp's table
// (intentional duplication — the SvgParser sweep on backlog will
// collapse both copies into one canonical lookup; until then, two
// tables in two places is the explicit "we know about this" state).
struct NamedColor {
  const char *name;
  uint32_t rgb;
};
constexpr NamedColor k_named_colors[] = {
    {"black", 0x000000},   {"white", 0xffffff},   {"red", 0xff0000},
    {"green", 0x008000},   {"blue", 0x0000ff},    {"yellow", 0xffff00},
    {"cyan", 0x00ffff},    {"magenta", 0xff00ff}, {"orange", 0xffa500},
    {"purple", 0x800080},  {"grey", 0x808080},    {"gray", 0x808080},
    {"silver", 0xc0c0c0},  {"navy", 0x000080},    {"teal", 0x008080},
    {"maroon", 0x800000},  {"lime", 0x00ff00},    {"aqua", 0x00ffff},
    {"fuchsia", 0xff00ff}, {"olive", 0x808000},
};

// Lowercase a single-character: ASCII-safe, no locale. Matches the
// permissive token-comparison shape SvgParser uses (it compares
// against lowercase entries but doesn't lowercase the input; we go
// one better here so "Red" and "RED" both parse as the named colour).
inline char ascii_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
}

std::string ascii_lowercased(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s)
    out.push_back(ascii_lower(c));
  return out;
}

// Trim leading/trailing ASCII whitespace.
std::string trimmed(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t'))
    ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t'))
    --b;
  return s.substr(a, b - a);
}

} // namespace

::Curvz::FillStyle fill_attr_to_fill_style(const std::string &token_raw) {
  using FS = ::Curvz::FillStyle;
  FS fs;
  std::string val = trimmed(token_raw);

  // Empty / currentColor — both map to CurrentColor. The default-
  // constructed FillStyle already has type == CurrentColor, but
  // we set it explicitly to be readable.
  if (val.empty()) {
    fs.type = FS::Type::CurrentColor;
    return fs;
  }
  {
    std::string lc = ascii_lowercased(val);
    if (lc == "currentcolor") {
      fs.type = FS::Type::CurrentColor;
      return fs;
    }
    if (lc == "none") {
      fs.type = FS::Type::None;
      return fs;
    }
  }

  // #RRGGBB hex.
  if (val.size() == 7 && val[0] == '#') {
    unsigned rgb = 0;
    if (std::sscanf(val.c_str() + 1, "%x", &rgb) == 1) {
      fs.type = FS::Type::Solid;
      fs.r = ((rgb >> 16) & 0xff) / 255.0;
      fs.g = ((rgb >> 8) & 0xff) / 255.0;
      fs.b = (rgb & 0xff) / 255.0;
      fs.a = 1.0;
      return fs;
    }
  }

  // #RGB short-form (expanded to RRGGBB).
  if (val.size() == 4 && val[0] == '#') {
    unsigned rgb = 0;
    if (std::sscanf(val.c_str() + 1, "%x", &rgb) == 1) {
      int r = (rgb >> 8) & 0xf;
      int g = (rgb >> 4) & 0xf;
      int b = rgb & 0xf;
      fs.type = FS::Type::Solid;
      fs.r = (r | (r << 4)) / 255.0;
      fs.g = (g | (g << 4)) / 255.0;
      fs.b = (b | (b << 4)) / 255.0;
      fs.a = 1.0;
      return fs;
    }
  }

  // rgb(r,g,b) — integer 0-255 channels.
  if (val.rfind("rgb(", 0) == 0) {
    int r = 0, g = 0, b = 0;
    if (std::sscanf(val.c_str(), "rgb(%d,%d,%d)", &r, &g, &b) == 3) {
      fs.type = FS::Type::Solid;
      fs.r = r / 255.0;
      fs.g = g / 255.0;
      fs.b = b / 255.0;
      fs.a = 1.0;
      return fs;
    }
  }

  // rgba(r,g,b,a) — integer rgb, float a.
  if (val.rfind("rgba(", 0) == 0) {
    int r = 0, g = 0, b = 0;
    float a = 1.0f;
    if (std::sscanf(val.c_str(), "rgba(%d,%d,%d,%f)", &r, &g, &b, &a) == 4) {
      fs.type = FS::Type::Solid;
      fs.r = r / 255.0;
      fs.g = g / 255.0;
      fs.b = b / 255.0;
      fs.a = a;
      return fs;
    }
  }

  // Named — case-insensitive lookup against the 19-name subset.
  {
    std::string lc = ascii_lowercased(val);
    for (const auto &nc : k_named_colors) {
      if (lc == nc.name) {
        fs.type = FS::Type::Solid;
        fs.r = ((nc.rgb >> 16) & 0xff) / 255.0;
        fs.g = ((nc.rgb >> 8) & 0xff) / 255.0;
        fs.b = (nc.rgb & 0xff) / 255.0;
        fs.a = 1.0;
        return fs;
      }
    }
  }

  // Unknown / url(#...) without a defs table / unrecognised paint
  // server — degrade to CurrentColor. Matches SvgParser's safe-
  // default. No log line at this seam: callers from script land
  // should see "I typed something the verb didn't recognise, it
  // landed as currentColor" through the read-side query rather
  // than through curvz.log.
  fs.type = FS::Type::CurrentColor;
  return fs;
}

std::string fill_style_to_fill_attr(const ::Curvz::FillStyle &fs) {
  using FS = ::Curvz::FillStyle;
  switch (fs.type) {
  case FS::Type::None:
    return "none";
  case FS::Type::CurrentColor:
    return "currentColor";
  case FS::Type::Solid: {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x",
                  (int)std::round(fs.r * 255), (int)std::round(fs.g * 255),
                  (int)std::round(fs.b * 255));
    return buf;
  }
  case FS::Type::LinearGradient:
  case FS::Type::RadialGradient: {
    // No collector context at the script-side seam — degrade
    // to first-stop hex (or the remembered solid colour if
    // stops is empty). Matches SvgWriter's fallback when
    // g_grad_collector is null.
    double r = fs.r, g = fs.g, b = fs.b;
    if (!fs.stops.empty()) {
      r = fs.stops.front().r;
      g = fs.stops.front().g;
      b = fs.stops.front().b;
    }
    char buf[8];
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", (int)std::round(r * 255),
                  (int)std::round(g * 255), (int)std::round(b * 255));
    return buf;
  }
  }
  return "none"; // unreachable; silences -Wreturn-type
}

// ── Welcome SVG resolver (s294 m5a) ──────────────────────────────────────────
// Two-tier resolution: user folder first (random pick), bundled fallback
// second. Empty return = "skip autoplay" — see header docs for the full
// contract.
std::string resolve_welcome_svg_path() {
  namespace fs = std::filesystem;

  // ── Tier 1: user-supplied SVGs in ~/.config/curvz/welcome/ ─────────────────
  // Mirror AppPreferences's prefs_path() seam exactly: XDG_CONFIG_HOME wins
  // if set, else $HOME/.config, else "." (the same defensive last fallback).
  std::string user_dir;
  {
    const char *xdg = std::getenv("XDG_CONFIG_HOME");
    const char *home = std::getenv("HOME");
    std::string base = xdg ? xdg : (home ? std::string(home) + "/.config" : ".");
    user_dir = base + "/curvz/welcome";
  }

  std::vector<std::string> user_svgs;
  std::error_code ec;
  if (fs::is_directory(user_dir, ec)) {
    for (const auto &entry : fs::directory_iterator(user_dir, ec)) {
      if (ec)
        break;
      if (!entry.is_regular_file(ec))
        continue;
      // Case-insensitive .svg check — users on case-sensitive filesystems
      // may have legitimately-named .SVG files from upstream tooling.
      std::string ext = entry.path().extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(),
                     [](unsigned char c) { return std::tolower(c); });
      if (ext == ".svg")
        user_svgs.push_back(entry.path().string());
    }
  }

  if (!user_svgs.empty()) {
    // std::mt19937 seeded from random_device — better entropy than std::rand
    // and doesn't share global state with anyone else's rand calls. Static
    // so successive launches in the same process (e.g. via Application
    // re-activation) don't reseed to the same value.
    static std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<std::size_t> dist(0, user_svgs.size() - 1);
    return user_svgs[dist(rng)];
  }

  // ── Tier 2: bundled scott-bug installed at share/curvz/welcome/ ────────────
  // The CMake install rule lands scott-bug.svg at
  // ${CMAKE_INSTALL_DATADIR}/curvz/welcome/scott-bug.svg. Standard Linux
  // installs put that at /usr/share or /usr/local/share; Flatpak bind-mounts
  // it at /app/share. Try the common locations in order — the first one
  // that resolves wins. Cheaper than threading the install prefix through
  // a compile-time macro for a six-entry probe list.
  static const char *const candidates[] = {
      "/app/share/curvz/welcome/scott-bug.svg",       // Flatpak
      "/usr/local/share/curvz/welcome/scott-bug.svg", // local install
      "/usr/share/curvz/welcome/scott-bug.svg",       // distro install
  };
  // s361 — per-user install (cmake default prefix is now ~/.local) lands at
  // $XDG_DATA_HOME/curvz/welcome, else ~/.local/share/curvz/welcome. Probed
  // first: a user-prefix install is the one the user most recently chose.
  {
    const char *xdg_data = std::getenv("XDG_DATA_HOME");
    const char *home = std::getenv("HOME");
    std::string base = (xdg_data && *xdg_data)
                           ? std::string(xdg_data)
                           : (home ? std::string(home) + "/.local/share" : "");
    if (!base.empty()) {
      std::string p = base + "/curvz/welcome/scott-bug.svg";
      if (fs::is_regular_file(p, ec))
        return p;
    }
  }
  for (const char *p : candidates) {
    if (fs::is_regular_file(p, ec))
      return p;
  }

  // ── Tier 3: nothing found, caller skips autoplay ───────────────────────────
  return {};
}

// ── Per-run formatting span pump (s326 m2) ──────────────────────────────────
// Flat-model implementation of the §1/§7 apply seam. See curvz_utils.hpp for
// the contract. `Curvz::AttrSpan` is now a complete type (SceneNode.hpp is
// included above), so these bodies can read/write the struct directly.

namespace {

// Value equality for one attribute type. String-valued attrs (font family)
// compare svalue; everything else compares ivalue (weight, style, underline,
// size, packed colour). Keeping the split in one helper means the three
// public pumps never re-derive "which field is the value."
inline bool attr_value_eq(const Curvz::AttrSpan& s,
                          int type, long ivalue, const std::string& svalue) {
  if (s.type != type) return false;
  // String-valued attrs compare svalue; everything else compares ivalue.
  // Family is the original string attr (s330 — the real PANGO_ATTR_FAMILY enum
  // == 2, NOT a hardcoded id; a prior `kFamily = 1` mis-transcription made this
  // branch never fire, so every family span compared equal by ivalue (always 0)
  // and abutting different-font spans wrongly coalesced -> set-on-a-range got
  // swallowed by its neighbour, the "all or nothing" font bug). s335 — tabs is
  // the second string attr: its whole stop list rides svalue (ivalue always 0),
  // so it MUST compare svalue or the same coalesce bug recurs (two paragraphs
  // with different tab lists would read as one).
  const bool is_string = (type == PANGO_ATTR_FAMILY) ||
                         (type == curvz::utils::kCurvzTabsAttr);
  return is_string ? (s.svalue == svalue) : (s.ivalue == ivalue);
}

} // namespace

bool range_has_attr(const std::vector<Curvz::AttrSpan>& spans,
                    int type, long ivalue, const std::string& svalue,
                    unsigned a, unsigned b) {
  if (a >= b) return false;
  // Walk the gap line: every byte in [a,b) must be covered by at least one
  // matching span. Coverage can come from several spans (they may abut or
  // overlap), so we sweep a cursor forward, extending it past any matching
  // span that starts at-or-before it. If the cursor can't advance past some
  // byte < b, that byte is uncovered -> not "everywhere."
  unsigned covered_to = a;
  bool progressed = true;
  while (covered_to < b && progressed) {
    progressed = false;
    for (const auto& s : spans) {
      if (!attr_value_eq(s, type, ivalue, svalue)) continue;
      if (s.start_byte <= covered_to && s.end_byte > covered_to) {
        covered_to = s.end_byte;
        progressed = true;
      }
    }
  }
  return covered_to >= b;
}

void clear_attr_over_range(std::vector<Curvz::AttrSpan>& spans,
                           int type, unsigned a, unsigned b) {
  if (a >= b) return;
  std::vector<Curvz::AttrSpan> out;
  out.reserve(spans.size() + 2);
  for (const auto& s : spans) {
    if (s.type != type || s.end_byte <= a || s.start_byte >= b) {
      // Different type, or no overlap with [a,b): survives untouched.
      out.push_back(s);
      continue;
    }
    // Overlaps [a,b): keep the slivers outside the range, drop the middle.
    if (s.start_byte < a) {
      Curvz::AttrSpan left = s;
      left.end_byte = a;
      out.push_back(left);
    }
    if (s.end_byte > b) {
      Curvz::AttrSpan right = s;
      right.start_byte = b;
      out.push_back(right);
    }
  }
  spans.swap(out);
}

void set_attr_over_range(std::vector<Curvz::AttrSpan>& spans,
                         int type, long ivalue, const std::string& svalue,
                         unsigned a, unsigned b) {
  if (a >= b) return;
  // Clear the type in-range so the byte holds exactly one value of it, then
  // insert the new span.
  clear_attr_over_range(spans, type, a, b);
  Curvz::AttrSpan ns;
  ns.type = type;
  ns.ivalue = ivalue;
  ns.svalue = svalue;
  ns.start_byte = a;
  ns.end_byte = b;
  spans.push_back(ns);

  // Merge abutting/overlapping same-value spans of this type so the list
  // doesn't fragment as edits churn it (the §1 normalize, done locally for
  // the touched type). Sort the type's spans by start, coalesce, leave other
  // types in place.
  std::vector<Curvz::AttrSpan> same, other;
  same.reserve(spans.size());
  for (const auto& s : spans) {
    if (s.type == type && attr_value_eq(s, type, ivalue, svalue))
      same.push_back(s);
    else
      other.push_back(s);
  }
  std::sort(same.begin(), same.end(),
            [](const Curvz::AttrSpan& x, const Curvz::AttrSpan& y) {
              return x.start_byte < y.start_byte;
            });
  std::vector<Curvz::AttrSpan> merged;
  for (const auto& s : same) {
    if (!merged.empty() && s.start_byte <= merged.back().end_byte) {
      if (s.end_byte > merged.back().end_byte)
        merged.back().end_byte = s.end_byte;
    } else {
      merged.push_back(s);
    }
  }
  other.insert(other.end(), merged.begin(), merged.end());
  spans.swap(other);
}

bool toggle_attr_over_range(std::vector<Curvz::AttrSpan>& spans,
                            int type, long ivalue, const std::string& svalue,
                            unsigned a, unsigned b) {
  if (a >= b) return false;
  if (range_has_attr(spans, type, ivalue, svalue, a, b)) {
    clear_attr_over_range(spans, type, a, b);
    return false;  // toggled off
  }
  set_attr_over_range(spans, type, ivalue, svalue, a, b);
  return true;     // toggled on
}

// s339 — edit-path span maintenance (see header for the why). Bidirectional,
// defined together so a change to one forces seeing the other.
void shift_spans_on_insert(std::vector<Curvz::AttrSpan>& spans,
                           unsigned pos, unsigned n) {
  if (n == 0) return;
  for (auto& s : spans) {
    if (s.end_byte <= pos) {
      // Before the caret, or ending exactly at it. A span ending exactly at
      // pos EXTENDS, so text typed/pasted at a run's right edge joins that run
      // (left-inherit, the Word convention). Ending strictly before: untouched.
      if (s.end_byte == pos) s.end_byte += n;
    } else if (s.start_byte >= pos) {
      // At/after the caret. A span starting exactly at pos shifts rather than
      // absorbs — the new bytes belong to the left run, not this one.
      s.start_byte += n;
      s.end_byte   += n;
    } else {
      // Straddles (start < pos < end): grow to cover the inserted bytes, so
      // they inherit the run the caret sits inside. This is the whole of
      // "paste/typing remembers the destination format" — no extra lookup.
      s.end_byte += n;
    }
  }
}

void shift_spans_on_delete(std::vector<Curvz::AttrSpan>& spans,
                           unsigned pos, unsigned n) {
  if (n == 0) return;
  const unsigned d1 = pos + n;  // exclusive end of the deleted range
  // Remap a byte offset through the deletion: before -> unchanged; after ->
  // slides back by n; inside -> collapses to the deletion point. Unsigned-safe
  // because the (x >= d1) branch guarantees x - n >= pos >= 0.
  auto remap = [pos, n, d1](unsigned x) -> unsigned {
    if (x <= pos) return x;
    if (x >= d1)  return x - n;
    return pos;
  };
  std::vector<Curvz::AttrSpan> kept;
  kept.reserve(spans.size());
  for (auto& s : spans) {
    unsigned ns = remap(s.start_byte);
    unsigned ne = remap(s.end_byte);
    if (ne > ns) {                 // survived with positive width
      s.start_byte = ns;
      s.end_byte   = ne;
      kept.push_back(s);
    }
    // ne <= ns: the span lay entirely within the deleted range — drop it.
  }
  spans.swap(kept);
}

// ── s339-cont — clipboard char-carry pumps ───────────────────────────────────
// Contract in curvz_utils.hpp. capture clips+rebases the character spans over a
// selection; apply strips the destination's dragged-in character formatting and
// replays the captured runs at the paste point. Paragraph-snapped spans are
// invisible to both (the destination paragraph owns them).

std::vector<Curvz::AttrSpan>
capture_char_runs(const std::vector<Curvz::AttrSpan>& spans,
                  unsigned a, unsigned b) {
  std::vector<Curvz::AttrSpan> out;
  if (a >= b) return out;
  out.reserve(spans.size());
  for (const auto& s : spans) {
    if (is_paragraph_attr(s.type)) continue;       // destination supplies these
    const unsigned ss = std::max(s.start_byte, a);
    const unsigned se = std::min(s.end_byte,   b);
    if (ss >= se) continue;                         // no overlap with selection
    Curvz::AttrSpan c = s;
    c.start_byte = ss - a;                          // rebase: selection start = 0
    c.end_byte   = se - a;
    out.push_back(c);
  }
  return out;
}

void apply_char_runs(std::vector<Curvz::AttrSpan>& spans,
                     const std::vector<Curvz::AttrSpan>& runs,
                     unsigned at, unsigned len) {
  if (len == 0) return;
  const unsigned a = at;
  const unsigned b = at + len;

  // (1) Strip character formatting the insert pump's left-inherit dragged across
  //     the pasted range. Same clip shape as clear_attr_over_range but spanning
  //     ALL character types at once; paragraph spans pass through untouched so
  //     the destination paragraph keeps its leading/align/indent/tabs.
  std::vector<Curvz::AttrSpan> kept;
  kept.reserve(spans.size() + 4);
  for (const auto& s : spans) {
    if (is_paragraph_attr(s.type) || s.end_byte <= a || s.start_byte >= b) {
      kept.push_back(s);
      continue;
    }
    if (s.start_byte < a) { Curvz::AttrSpan l = s; l.end_byte   = a; kept.push_back(l); }
    if (s.end_byte   > b) { Curvz::AttrSpan r = s; r.start_byte = b; kept.push_back(r); }
    // the [a,b) overlap is dropped — pasted bytes reset to the tb default floor.
  }
  spans.swap(kept);

  // (2) Replay the captured runs, rebased to the paste point. set_attr_over_range
  //     re-clips and merges per type, so the bag stays canonical and source wins
  //     wherever the source carried an explicit value.
  for (const auto& r : runs) {
    unsigned rs = a + r.start_byte;
    unsigned re = a + r.end_byte;
    if (rs >= b) continue;                          // run starts past the paste
    if (re > b)  re = b;                            // clamp a run that overshoots
    if (rs >= re) continue;
    set_attr_over_range(spans, r.type, r.ivalue, r.svalue, rs, re);
  }
}

std::pair<unsigned, unsigned>
snap_range_to_paragraphs(const std::string& buf, unsigned a, unsigned b) {
  const unsigned n = (unsigned)buf.size();
  if (a > n) a = n;
  if (b > n) b = n;
  unsigned pa = a;
  while (pa > 0 && buf[pa - 1] != '\n') --pa;
  unsigned pb = b;
  // Guard pb == 0 (buf[pb-1] would underflow unsigned and index OOB); a
  // paragraph starting at 0 has no preceding '\n', so pb == 0 just advances.
  while (pb < n && (pb == 0 || buf[pb - 1] != '\n')) ++pb;
  if (pb < b) pb = b;
  if (pb == pa) pb = std::min(n, pa + 1);   // non-empty for a bare caret
  return {pa, pb};
}

// s340 — see header. Generic covering-run svalue read; first/only covering run
// wins (paragraph attrs are snapped + non-overlapping).
std::string paragraph_attr_svalue_for_byte(const std::vector<Curvz::AttrSpan>& spans,
                                           int type, unsigned byte) {
  for (const auto& s : spans)
    if (s.type == type && s.start_byte <= byte && s.end_byte > byte)
      return s.svalue;
  return std::string();
}

// s340 — see header. Snap to paragraph boundaries, then bind (set span) or, for
// an empty id, unbind (clear span). Composes snap + set/clear; no new logic.
void set_paragraph_style(std::vector<Curvz::AttrSpan>& spans, const std::string& buf,
                         const std::string& style_id, unsigned a, unsigned b) {
  if (a > b) std::swap(a, b);
  auto [pa, pb] = snap_range_to_paragraphs(buf, a, b);
  if (pb <= pa) return;
  if (style_id.empty())
    clear_attr_over_range(spans, kCurvzStyleAttr, pa, pb);
  else
    set_attr_over_range(spans, kCurvzStyleAttr, 0, style_id, pa, pb);
}

std::vector<Curvz::AttrSpan>
capture_para_runs(const std::string& buf,
                  const std::vector<Curvz::AttrSpan>& spans,
                  double global_leading_px,
                  unsigned a, unsigned b) {
  std::vector<Curvz::AttrSpan> out;
  if (a >= b) return out;

  // (1) Explicit paragraph spans (leading / align / indents / tabs): clip to
  //     the selection and rebase to byte 0. Mirror of capture_char_runs.
  for (const auto& s : spans) {
    if (!is_paragraph_attr(s.type)) continue;
    const unsigned ss = std::max(s.start_byte, a);
    const unsigned se = std::min(s.end_byte,   b);
    if (ss >= se) continue;
    Curvz::AttrSpan c = s;
    c.start_byte = ss - a;
    c.end_byte   = se - a;
    out.push_back(c);
  }

  // (2) Fold the GLOBAL leading. A textbox-wide line spacing lives in the node
  //     scalar (text_line_height), not in a span; without this, a fragment that
  //     isn't under an explicit leading run carries no spacing. For each
  //     selected paragraph segment lacking an explicit leading span in the
  //     SOURCE, synthesize a leading run carrying the global value, rebased.
  if (global_leading_px > 0.0) {
    const long gl = std::lround(global_leading_px * (double)PANGO_SCALE);
    auto has_explicit_lead = [&](unsigned byte) -> bool {
      for (const auto& s : spans)
        if (s.type == kCurvzLeadingAttr &&
            s.start_byte <= byte && s.end_byte > byte)
          return true;
      return false;
    };
    unsigned seg = a;
    while (seg < b) {
      unsigned nl = seg;
      while (nl < b && buf[nl] != '\n') ++nl;          // next '\n' or b
      const unsigned seg_end = (nl < b) ? nl + 1 : b;  // include the '\n'
      if (!has_explicit_lead(seg)) {
        Curvz::AttrSpan run;
        run.type       = kCurvzLeadingAttr;
        run.ivalue     = gl;
        run.start_byte = seg - a;                      // rebase
        run.end_byte   = seg_end - a;
        out.push_back(run);
      }
      seg = seg_end;
    }
  }
  return out;
}

void apply_para_runs(const std::string& buf,
                     std::vector<Curvz::AttrSpan>& spans,
                     const std::vector<Curvz::AttrSpan>& runs,
                     unsigned at, unsigned len) {
  if (len == 0 || runs.empty()) return;
  const unsigned lo = at;
  const unsigned hi = at + len;
  for (const auto& r : runs) {
    unsigned rs = at + r.start_byte;
    unsigned re = at + r.end_byte;
    if (rs < lo) rs = lo;
    if (re > hi) re = hi;
    if (rs >= re) continue;
    // Snap to the destination paragraph(s) the run lands in, then set. No
    // strip: source wins only where it carried a value; a paragraph the paste
    // merged into keeps its own unspecified paragraph attrs. set_attr_over_range
    // clears+sets its own type, so re-pasting is idempotent and the bag stays
    // canonical.
    auto [pa, pb] = snap_range_to_paragraphs(buf, rs, re);
    set_attr_over_range(spans, r.type, r.ivalue, r.svalue, pa, pb);
  }
}

// ── s335 — tab-spec codec ─────────────────────────────────────────────────────
// Bidirectional, defined together. The spec grammar is "pos,type;pos,type;..."
// (see curvz_utils.hpp kCurvzTabsAttr). parse is the tolerant reader; format is
// the canonicalising writer (sort, de-dupe, fixed precision) so a UI round-trip
// — format(parse(spec)) — is idempotent and stable across save/load.
std::vector<TabStop> parse_tab_spec(const std::string& spec) {
  std::vector<TabStop> out;
  size_t i = 0;
  while (i < spec.size()) {
    size_t semi = spec.find(';', i);
    std::string tok = spec.substr(i, semi == std::string::npos
                                         ? std::string::npos
                                         : semi - i);
    size_t comma = tok.find(',');
    if (comma != std::string::npos) {
      // Trim leading whitespace off the number for strtod's sake.
      std::string num = tok.substr(0, comma);
      std::string ty  = tok.substr(comma + 1);
      // s339 — an optional THIRD field (leader code) may follow a second comma:
      // "pos,type,leader". Split it off before reading the type; absent in
      // pre-s339 specs, so two-field tokens parse exactly as before.
      std::string ld;
      size_t comma2 = ty.find(',');
      if (comma2 != std::string::npos) {
        ld = ty.substr(comma2 + 1);
        ty = ty.substr(0, comma2);
      }
      char* endp = nullptr;
      double pos = std::strtod(num.c_str(), &endp);
      // Accept only if at least one digit parsed (endp moved past a digit).
      if (endp != num.c_str()) {
        // First non-space char of each field decides type / leader.
        char tc = 'L';
        for (char c : ty) { if (!std::isspace((unsigned char)c)) { tc = c; break; } }
        char lc = 0;
        for (char c : ld) { if (!std::isspace((unsigned char)c)) { lc = c; break; } }
        out.push_back({ pos, tab_align_from_char(tc), tab_leader_from_char(lc) });
      }
    }
    if (semi == std::string::npos) break;
    i = semi + 1;
  }
  return out;
}

std::string format_tab_spec(std::vector<TabStop> stops) {
  // Sort ascending by position; on a tie keep the LAST written (a re-set at the
  // same position replaces the earlier type) by stable-sorting then collapsing.
  std::stable_sort(stops.begin(), stops.end(),
                   [](const TabStop& a, const TabStop& b) { return a.pos < b.pos; });
  std::string out;          // separators BETWEEN tokens only, no trailing ';'
  double last_pos = 0.0;
  bool   have_last = false;
  for (const auto& s : stops) {
    // Format the position: %.4f then trim trailing zeros / dot — compact,
    // idempotent, sub-thousandth-px.
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.4f", s.pos);
    std::string num(buf);
    size_t dot = num.find('.');
    if (dot != std::string::npos) {
      size_t last_nz = num.find_last_not_of('0');
      if (last_nz == dot) last_nz = (dot == 0 ? 0 : dot - 1);  // strip the dot too
      num.erase(last_nz + 1);
    }
    std::string tok = num + "," + tab_align_to_char(s.type);
    // s339 — append the leader code only when set; None omits the field so
    // leaderless stops serialize identically to pre-s339.
    if (char lc = tab_leader_to_char(s.leader)) { tok += ','; tok += lc; }
    if (have_last && std::fabs(s.pos - last_pos) < 1e-4) {
      // Same position as the previous emitted stop — replace its token.
      size_t semi = out.rfind(';');
      out.erase(semi == std::string::npos ? 0 : semi + 1);
      out += tok;
    } else {
      if (have_last) out += ';';
      out += tok;
    }
    last_pos = s.pos;
    have_last = true;
  }
  return out;
}

} // namespace curvz::utils
