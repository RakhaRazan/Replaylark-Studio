#include "core/CommandStack.hpp"

#include <algorithm>

namespace replaylark {

CommandStack::CommandStack(size_t max_depth)
    : max_depth_(std::max<size_t>(1, max_depth)) {}

void CommandStack::pushAndExecute(std::unique_ptr<ICommand> command) {
    if (!command) {
        return;
    }

    command->execute();
    redo_stack_.clear();

    if (undo_stack_.size() >= max_depth_) {
        undo_stack_.pop_front();
    }
    undo_stack_.push_back(std::move(command));
}

bool CommandStack::undo() {
    if (undo_stack_.empty()) {
        return false;
    }

    std::unique_ptr<ICommand> cmd = std::move(undo_stack_.back());
    undo_stack_.pop_back();
    cmd->undo();
    redo_stack_.push_back(std::move(cmd));
    return true;
}

bool CommandStack::redo() {
    if (redo_stack_.empty()) {
        return false;
    }

    std::unique_ptr<ICommand> cmd = std::move(redo_stack_.back());
    redo_stack_.pop_back();
    cmd->execute();

    if (undo_stack_.size() >= max_depth_) {
        undo_stack_.pop_front();
    }
    undo_stack_.push_back(std::move(cmd));
    return true;
}

std::string CommandStack::undoLabel() const {
    return undo_stack_.empty() ? std::string{} : undo_stack_.back()->label();
}

std::string CommandStack::redoLabel() const {
    return redo_stack_.empty() ? std::string{} : redo_stack_.back()->label();
}

void CommandStack::clear() {
    undo_stack_.clear();
    redo_stack_.clear();
}

} // namespace replaylark
