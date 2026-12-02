// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Linked ONLY into the diagnostics executable. Does not intercept CRT malloc,
// HeapAlloc, DLL-local operators or allocations inside isolated worker processes.
#include "RealtimeAllocationTrace.h"
#include <cstdlib>
#include <malloc.h>
#include <new>
namespace {
thread_local cw::probe::Allocations *active=nullptr;
void allocated(std::size_t n) {if(active){const auto attempt=active->allocations.fetch_add(1,std::memory_order_relaxed);active->bytes.fetch_add(n,std::memory_order_relaxed);if(attempt==active->failAt.load(std::memory_order_relaxed))throw std::bad_alloc();}}
void freed(void *p) noexcept {if(p && active)active->deallocations.fetch_add(1,std::memory_order_relaxed);}
}
namespace cw::probe {void enter(Allocations *value) noexcept {active=value;}void leave() noexcept {active=nullptr;}}
void *operator new(std::size_t n){allocated(n);if(auto *p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void *operator new[](std::size_t n){return ::operator new(n);}
void operator delete(void *p) noexcept {freed(p);std::free(p);}
void operator delete[](void *p) noexcept {::operator delete(p);}
void operator delete(void *p,std::size_t) noexcept {::operator delete(p);}
void operator delete[](void *p,std::size_t) noexcept {::operator delete(p);}
void *operator new(std::size_t n,const std::nothrow_t &) noexcept {try{return ::operator new(n);}catch(...){return nullptr;}}
void *operator new[](std::size_t n,const std::nothrow_t &t) noexcept {return ::operator new(n,t);}
void operator delete(void *p,const std::nothrow_t &) noexcept {::operator delete(p);}
void operator delete[](void *p,const std::nothrow_t &) noexcept {::operator delete(p);}
void *operator new(std::size_t n,std::align_val_t alignment){allocated(n);if(auto *p=_aligned_malloc(n?n:1,std::size_t(alignment)))return p;throw std::bad_alloc();}
void *operator new[](std::size_t n,std::align_val_t alignment){return ::operator new(n,alignment);}
void operator delete(void *p,std::align_val_t) noexcept {freed(p);_aligned_free(p);}
void operator delete[](void *p,std::align_val_t a) noexcept {::operator delete(p,a);}
void operator delete(void *p,std::size_t,std::align_val_t a) noexcept {::operator delete(p,a);}
void operator delete[](void *p,std::size_t,std::align_val_t a) noexcept {::operator delete(p,a);}
void *operator new(std::size_t n,std::align_val_t a,const std::nothrow_t &) noexcept {try{return ::operator new(n,a);}catch(...){return nullptr;}}
void *operator new[](std::size_t n,std::align_val_t a,const std::nothrow_t &t) noexcept {return ::operator new(n,a,t);}
void operator delete(void *p,std::align_val_t a,const std::nothrow_t &) noexcept {::operator delete(p,a);}
void operator delete[](void *p,std::align_val_t a,const std::nothrow_t &) noexcept {::operator delete(p,a);}
