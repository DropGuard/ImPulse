#pragma once

struct State;
class DirectoryManager;
class DirectoryPresenter;

// Core owns both objects. Until a listing is attached there is no selection.
struct SelectionContext {
    explicit SelectionContext(const State &current) : state(current) {
    }

    const State &state;
    const DirectoryPresenter *folder = nullptr;
};
