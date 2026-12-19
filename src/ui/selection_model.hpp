#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace opendm {

/**
 * Toolkit-independent selection model supporting single click, Ctrl+Click toggle,
 * Shift+Click range selection, Ctrl+Shift+Click range extend, Ctrl+A select all,
 * and right-click preservation on selected rows.
 */
class TaskSelectionModel {
public:
    bool empty() const { return selected_.empty(); }
    size_t count() const { return selected_.size(); }

    bool is_selected(const std::string& id) const {
        return !id.empty() && selected_.count(id) > 0;
    }

    const std::string& primary_id() const { return primary_id_; }
    const std::string& anchor_id() const { return anchor_id_; }

    std::vector<std::string> ordered_selection(const std::vector<std::string>& visible_ids) const {
        std::vector<std::string> out;
        out.reserve(selected_.size());
        for (const auto& id : visible_ids) {
            if (selected_.count(id) > 0) {
                out.push_back(id);
            }
        }
        return out;
    }

    void clear() {
        selected_.clear();
        primary_id_.clear();
        anchor_id_.clear();
    }

    void select_single(const std::string& id) {
        selected_.clear();
        if (!id.empty()) {
            selected_.insert(id);
        }
        primary_id_ = id;
        anchor_id_ = id;
    }

    void select_all(const std::vector<std::string>& visible_ids) {
        selected_.clear();
        for (const auto& id : visible_ids) {
            if (!id.empty()) selected_.insert(id);
        }
        if (!visible_ids.empty()) {
            if (anchor_id_.empty() || selected_.count(anchor_id_) == 0) {
                anchor_id_ = visible_ids.front();
            }
            if (primary_id_.empty() || selected_.count(primary_id_) == 0) {
                primary_id_ = visible_ids.back();
            }
        } else {
            anchor_id_.clear();
            primary_id_.clear();
        }
    }

    void handle_click(const std::string& clicked_id,
                      const std::vector<std::string>& visible_ids,
                      unsigned int mouse_button,
                      bool ctrl,
                      bool shift) {
        if (clicked_id.empty()) return;

        // Right-click preserves an existing multi-selection when clicking inside it
        if (mouse_button == 3 && !ctrl && !shift) {
            if (is_selected(clicked_id)) {
                primary_id_ = clicked_id;
                return;
            }
            select_single(clicked_id);
            return;
        }

        if (shift) {
            auto idx_of = [&](const std::string& target) -> size_t {
                for (size_t i = 0; i < visible_ids.size(); ++i) {
                    if (visible_ids[i] == target) return i;
                }
                return visible_ids.size();
            };

            const size_t clicked_idx = idx_of(clicked_id);
            if (clicked_idx == visible_ids.size()) {
                select_single(clicked_id);
                return;
            }

            size_t anchor_idx = idx_of(anchor_id_);
            if (anchor_idx == visible_ids.size()) {
                anchor_idx = clicked_idx;
                anchor_id_ = clicked_id;
            }

            if (!ctrl) {
                selected_.clear();
            }
            const size_t lo = std::min(anchor_idx, clicked_idx);
            const size_t hi = std::max(anchor_idx, clicked_idx);
            for (size_t i = lo; i <= hi; ++i) {
                selected_.insert(visible_ids[i]);
            }
            primary_id_ = clicked_id;
            return;
        }

        if (ctrl) {
            if (selected_.count(clicked_id) > 0) {
                selected_.erase(clicked_id);
                if (primary_id_ == clicked_id) {
                    primary_id_.clear();
                    for (const auto& id : visible_ids) {
                        if (selected_.count(id) > 0) {
                            primary_id_ = id;
                            break;
                        }
                    }
                }
            } else {
                selected_.insert(clicked_id);
                primary_id_ = clicked_id;
            }
            anchor_id_ = clicked_id;
            return;
        }

        select_single(clicked_id);
    }

    void move_cursor(const std::vector<std::string>& visible_ids, int delta, bool shift) {
        if (visible_ids.empty() || delta == 0) return;

        size_t cur_idx = visible_ids.size();
        if (!primary_id_.empty()) {
            for (size_t i = 0; i < visible_ids.size(); ++i) {
                if (visible_ids[i] == primary_id_) {
                    cur_idx = i;
                    break;
                }
            }
        }

        size_t next_idx = 0;
        if (cur_idx == visible_ids.size()) {
            next_idx = (delta > 0) ? 0 : (visible_ids.size() - 1);
        } else if (delta < 0) {
            const size_t step = static_cast<size_t>(-delta);
            next_idx = (cur_idx > step) ? (cur_idx - step) : 0;
        } else {
            const size_t step = static_cast<size_t>(delta);
            next_idx = std::min(visible_ids.size() - 1, cur_idx + step);
        }

        handle_click(visible_ids[next_idx], visible_ids, 1, false, shift);
    }

    void prune_to_visible(const std::vector<std::string>& visible_ids) {
        if (selected_.empty() && anchor_id_.empty() && primary_id_.empty()) return;
        std::unordered_set<std::string> vis(visible_ids.begin(), visible_ids.end());

        for (auto it = selected_.begin(); it != selected_.end();) {
            if (vis.count(*it) == 0) {
                it = selected_.erase(it);
            } else {
                ++it;
            }
        }
        if (!anchor_id_.empty() && vis.count(anchor_id_) == 0) {
            anchor_id_.clear();
        }
        if (!primary_id_.empty() && vis.count(primary_id_) == 0) {
            primary_id_.clear();
            for (const auto& id : visible_ids) {
                if (selected_.count(id) > 0) {
                    primary_id_ = id;
                    break;
                }
            }
        }
    }

    void replace_selection(const std::vector<std::string>& ids,
                           const std::string& primary = "",
                           const std::string& anchor = "") {
        selected_.clear();
        for (const auto& id : ids) {
            if (!id.empty()) selected_.insert(id);
        }
        primary_id_ = !primary.empty() ? primary : (ids.empty() ? "" : ids.back());
        anchor_id_ = !anchor.empty() ? anchor : (ids.empty() ? "" : ids.front());
    }

private:
    std::unordered_set<std::string> selected_;
    std::string primary_id_;
    std::string anchor_id_;
};

} // namespace opendm
