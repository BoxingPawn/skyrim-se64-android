/* Shared source declarations for a native two-DSO language-level oracle. */
#pragma once
extern "C" void ehrest_event(unsigned);
struct CrossImageError {
 bool copied=false;
 CrossImageError()=default;
 CrossImageError(const CrossImageError&):copied(true){ehrest_event(7);}
 ~CrossImageError() noexcept {ehrest_event(copied?5:3);}
};
struct EhrestGuard {~EhrestGuard(){ehrest_event(1);}};
inline void ehrest_native_throw(unsigned mode){
 if(mode==5){try {EhrestGuard g;throw CrossImageError();}catch(...){ehrest_event(6);throw;}}
 else {EhrestGuard g;throw CrossImageError();}
}
extern "C" void ehrest_library_throw(unsigned);
extern "C" void ehrest_library_catch(unsigned,void(*)(unsigned));
