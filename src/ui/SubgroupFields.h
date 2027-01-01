// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/IntervalMapping.h"
#include "ui/Form.h"
#include <cstdio>

namespace cw {
inline std::string subgroupKey(const RationalBasis &b) {
    return b.standard && b.primes.front()==2?std::string{}:b.text;
}
// A partially typed fraction may be invalid for several frames. Keep the
// last complete column identities until the new list can be parsed.
inline bool subgroupField(Form &form,const char *label,std::string &input,std::string &bound,
                          int n,std::vector<int> *counts=nullptr,std::string *val=nullptr,
                          std::vector<std::string> *matrix=nullptr) {
    const auto read=[&]() {
        if(!trimBasis(input).empty())return RationalBasis::parse(input);
        std::size_t width=4;
        if(val && !val->empty())width=parseMappingNumbers(*val).size();
        if(matrix && !matrix->empty())width=parseMappingNumbers(matrix->front()).size();
        return RationalBasis::parse(defaultSubgroup(width));
    };
    try {bound=read()->text;}catch(const std::invalid_argument &){}
    if(!form.textField(label,input,"2.3.25.7.13/11"))return false;
    try {
        const auto b=read();
        if(bound.empty() || b->text==bound)return true;
        const auto old=RationalBasis::parse(bound);
        if(counts && !counts->empty()) {
            if(trimBasis(input).empty())counts->clear();
            else *counts=b->rebind(*old,*counts,std::vector<int>(b->names.size()));
        }
        const auto update=[&](std::string &row,std::vector<int> initial) {
            if(row.empty())return;
            const auto values=parseMappingNumbers(row);
            if(values.size()==old->names.size())row=mappingNumbers(b->rebind(*old,values,std::move(initial)));
        };
        if(val && n>0)update(*val,b->val(n));
        if(matrix)for(auto &r:*matrix)update(r,std::vector<int>(b->names.size()));
        bound=b->text;
    } catch(const std::invalid_argument &) {}
    return true;
}
inline bool wartFields(Form &form,std::string_view input,std::vector<int> &counts) {
    if(trimBasis(input).empty())return false;
    const auto b=RationalBasis::parse(input);
    if(b->standard && counts.empty() && b->primes.back()<=101)return false;
    auto next=counts;
    next.resize(b->names.size());
    bool changed=false;
    for(std::size_t i=0;i<next.size();++i)if(b->names[i]!="2")
        changed|=form.integer("Wart · "+b->names[i],next[i],0,128,0);
    if(changed) {
        if(std::ranges::all_of(next,[](int x){return !x;}))next.clear();
        counts=std::move(next);
    }
    return changed;
}
inline void valErrors(Form &form,const RationalBasis &b,int n,std::span<const int> row) {
    if(n<=0 || b.names.size()!=row.size() || b.standard)return;
    auto &ui=form.gui();
    for(std::size_t i=0;i<row.size();++i) {
        const auto r=form.row(float(ui.fontSize())+3);
        const float col=std::min(105.f,r.w*.35f);
        const float step=std::min(80.f,r.w*.28f);
        char error[64];
        std::snprintf(error,sizeof(error),"%+.3f¢",1200.*(double(row[i])/n-std::log2(b.ratios[i].value())));
        ui.label({r.x,r.y,r.w-step-col-8,r.h},b.names[i],ui.theme().textDim);
        ui.label({r.right()-col-step,r.y,step,r.h},std::to_string(row[i]),ui.theme().text,0,gui::Align::Right);
        ui.label({r.right()-col+4,r.y,col-4,r.h},error,ui.theme().textDim,0,gui::Align::Right);
    }
}
}
