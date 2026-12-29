#pragma once

#include <cstddef>
#include <deque>
#include <memory>
#include <string>

namespace replaylark {

class ICommand {
public:
    virtual ~ICommand() = default;
    virtual void execute() = 0;
    virtual void undo() = 0;
    virtual std::string label() const = 0;
};

class CommandStack {
public:
    static constexpr size_t kDefaultMaxDepth = 200;

    explicit CommandStack(size_t max_depth = kDefaultMaxDepth);

    void pushAndExecute(std::unique_ptr<ICommand> command);
    bool undo();
    bool redo();

    bool canUndo() const noexcept { return !undo_stack_.empty(); }
    bool canRedo() const noexcept { return !redo_stack_.empty(); }

    size_t undoCount() const noexcept { return undo_stack_.size(); }
    size_t redoCount() const noexcept { return redo_stack_.size(); }
    size_t maxDepth() const noexcept { return max_depth_; }

    std::string undoLabel() const;
    std::string redoLabel() const;

    void clear();

private:
    size_t max_depth_ = kDefaultMaxDepth;
    std::deque<std::unique_ptr<ICommand>> undo_stack_;
    std::deque<std::unique_ptr<ICommand>> redo_stack_;
};

} // namespace replaylark
