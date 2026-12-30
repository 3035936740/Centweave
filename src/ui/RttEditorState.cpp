// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/RttEditor.h"
#include <charconv>

namespace cw {
RttEditor::RttEditor(std::optional<IntervalMapping> source):original(std::move(source)),draft(rtt::pure()) {
    if(original)try {
        copy=rtt::adopt(*original);
        if(original->kind==MappingKind::Regular)draft=*copy;
    } catch(const std::invalid_argument &e) {readOnly=e.what();}
    resetUi();
}
void RttEditor::store(IntervalMapping next) {
    if(draft!=next) {
        undo.push_back(std::move(draft));
        if(undo.size()>historyLimit)undo.erase(undo.begin(),undo.end()-historyLimit);
        draft=std::move(next);
        redo.clear();
    }
    resetUi();
}
void RttEditor::recall(bool forward) {
    auto &from=forward?redo:undo;
    auto &to=forward?undo:redo;
    if(from.empty() || gesture)return;
    to.push_back(std::move(draft));
    draft=std::move(from.back());from.pop_back();
    resetUi();
}
double RttEditor::current(const std::string &row) const {
    return rtt::value(draft,rtt::interval(draft.basis,row));
}
void RttEditor::select(const std::string &row) {
    const double cents=current(row);
    char buf[64];
    const auto end=std::to_chars(buf,buf+sizeof buf,cents).ptr;
    value.assign(buf,end);
    selected=row;
}
void RttEditor::resetUi() {
    basis=mappingNumbers(draft.basis,".");
    try {select(selected);}
    catch(const std::invalid_argument &){select("2/1");}
    notice.clear();error.clear();impact.reset();precise=false;
}
void RttEditor::startDrag(std::string row) {
    select(row);
    gesture=draft;
    dragging=std::move(row);
}
void RttEditor::drag(double cents) {
    if(!gesture)return;
    // Always start at the press-time state. A rejected sample leaves the
    // last good tuning intact. No history copies per mouse event.
    draft=rtt::solve(*gesture,*gesture->constraints,rtt::Adjustment{dragging,cents});
    error.clear();notice.clear();impact.reset();
    select(dragging);
}
void RttEditor::endDrag(bool cancel) {
    if(!gesture)return;
    auto next=std::move(draft);
    draft=std::move(*gesture);
    gesture.reset();dragging.clear();
    if(cancel)resetUi();
    else {
        const auto warning=error;
        store(std::move(next));
        error=warning;
    }
}
}
