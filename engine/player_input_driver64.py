"""Production shell-input wiring; leaves the CPU ABI and strict prefix alone.

Called after script-events wiring so that the explicitly enabled virtual test
controller still wins. No changes to the supervisor's run scripts or caches.
"""
def patch_player_input64(source):
    def once(old,new):
        nonlocal source
        if source.count(old)!=1:
            raise ValueError('player input anchor changed: '+old[:100])
        source=source.replace(old,new,1)
    once('static int child_headless_focus(void*w,int*out){return child_headless_get_visibility(w,out);}',
         '''static int child_player_active=-1,child_player_delivering;
static int child_headless_focus(void*w,int*out){
 int visible;if(!child_headless_get_visibility(w,&visible)||!out)return 0;
 if(child_player_delivering){*out=visible&&(child_player_delivering==2);return 1;}
 int focus;int rc=se_native_sdl_player_focus(&focus);if(rc<0)return 0;*out=visible&&(rc?focus:1);return 1;
}''')
    once(' if(!child_win_foreground(child_native_window.native_window)){fprintf(stderr,"original_SetForegroundWindow hwnd=0x%llx result=0 native_focus=0\\n",(unsigned long long)handle);return se_crt_return(c,0);}\n const uint32_t messages[]={0x1c,0x86,6,7};\n for(unsigned i=0;i<4;++i){uint64_t result=0;fprintf(stderr,"original_window_callback begin procedure=0x%llx hwnd=0x%llx message=0x%x native_focus=1\\n",(unsigned long long)child_window_class->procedure,(unsigned long long)handle,messages[i]);\n  int rc=se_window_message64(c,child_window_class->procedure,handle,messages[i],messages[i]==7?0:1,0,&result);if(rc)return rc;\n  fprintf(stderr,"original_window_callback done message=0x%x result=0x%llx\\n",messages[i],(unsigned long long)result);\n }\n fprintf(stderr,"original_SetForegroundWindow hwnd=0x%llx result=1 native_focus=1 callbacks=4\\n",(unsigned long long)handle);return se_crt_return(c,1);',
         ' if(!child_win_foreground(child_native_window.native_window)){child_player_active=0;fprintf(stderr,"original_SetForegroundWindow hwnd=0x%llx result=0 native_focus=0\\n",(unsigned long long)handle);return se_crt_return(c,0);}\n const uint32_t messages[]={0x1c,0x86,6,7};child_player_delivering=2;\n for(unsigned i=0;i<4;++i){uint64_t result=0;fprintf(stderr,"original_window_callback begin procedure=0x%llx hwnd=0x%llx message=0x%x native_focus=1\\n",(unsigned long long)child_window_class->procedure,(unsigned long long)handle,messages[i]);\n  int rc=se_window_message64(c,child_window_class->procedure,handle,messages[i],messages[i]==7?0:1,0,&result);if(rc){child_player_delivering=0;return rc;}\n  fprintf(stderr,"original_window_callback done message=0x%x result=0x%llx\\n",messages[i],(unsigned long long)result);\n }\n child_player_delivering=0;child_player_active=1;fprintf(stderr,"original_SetForegroundWindow hwnd=0x%llx result=1 native_focus=1 callbacks=4\\n",(unsigned long long)handle);return se_crt_return(c,1);')
    once('static int child_win_foreground(void*w){return child_headless_profile()?w==(void*)UINT64_C(1):se_native_sdl_foreground(w);}',
         'static int child_win_foreground(void*w){if(!child_headless_profile())return se_native_sdl_foreground(w);int focus;return child_headless_focus(w,&focus)&&focus;}')
    # GetState/GetCapabilities execute under the existing process guest turn.
    # A companion may explicitly say no pad. Old v2-only Core fixtures retain
    # their established connected-controller profile.
    once('if(user||!context)return 0;if(se_xinput_shm_read(context,&state))',
         'if(!context)return se_dinput8_controller_state(child_input,user,out);if(user)return 0;int connected;int transport=se_native_sdl_player_connected(&connected);if(transport<0)return -1;if(transport&&!connected)return 0;if(se_xinput_shm_read(context,&state))')
    once('if(user||!context)return 0;if(!se_xinput_shm_read(context,&state))',
         'if(!context)return se_dinput8_controller_caps(child_input,user,out);if(user)return 0;int connected;int transport=se_native_sdl_player_connected(&connected);if(transport<0)return -1;if(transport&&!connected)return 0;if(!se_xinput_shm_read(context,&state))')
    once('static SeXInputSnapshot64 last;static int have_last;SeXInputSnapshot64 state;',
         'SeXInputSnapshot64 state;')
    once('if(se_xinput_shm_read(context,&state)){last=state;have_last=1;}else if(have_last)state=last;else return 0;',
         'if(!se_xinput_shm_read(context,&state))return -1;')
    # Virtual touch/script devices and the Android physical-input transport
    # advertise no motor provider. Return an honest Win32 failure code.
    once('if(child_script_xinput((uint32_t)c->r[1],scripted_motor_state)){c->rip=UINT64_C(0x7001000c90);return c->error=SE_TARGET;}',
         'if(child_script_xinput((uint32_t)c->r[1],scripted_motor_state))return se_xinput_no_motors_import64(c,1);')
    once('uint64_t pc=c->rip,vibration=se_winarg(c,1);uint32_t user=(uint32_t)se_winarg(c,0);int rc=se_xinput_set_state_import(c,child_controller_inventory,child_input);',
         'uint64_t pc=c->rip,vibration=se_winarg(c,1);uint32_t user=(uint32_t)se_winarg(c,0);int rc;if(child_xinput_open()){int connected=1;int transport=se_native_sdl_player_connected(&connected);if(transport<0)return c->error=SE_TARGET;rc=se_xinput_no_motors_import64(c,connected);}else rc=se_xinput_set_state_connected_import(c,se_dinput8_controller_vibrate,child_input);')
    once('static int child_peek_message(SeCpu*c){', '''static int child_player_events(SeCpu*c){
 if(child_player_delivering||!child_input||child_window_phase!=2)return 0;
 if(se_dinput8_pump(child_input)<0)return c->error=SE_TARGET;
 int focus;int transport=se_native_sdl_player_focus(&focus);if(transport<0)return c->error=SE_TARGET;
 if(!transport)return 0;
 if(child_player_active<0){child_player_active=focus;return 0;}
 if(child_player_active==focus)return 0;
 /* Synchronous native activation delivery at the main window message pump.
  * Genuine original WndProc callbacks, never guest field/register patches.
  * Encode the transition focus in child_player_delivering (1=loss, 2=gain) so
  * DefWindowProcA sees a coherent focus snapshot even if UI flips focus
  * mid-callback; the next PeekMessageA delivers any subsequent transition. */
 const uint32_t gain[]={0x1c,0x86,6,7},loss[]={8,6,0x86,0x1c};
 const uint32_t*messages=focus?gain:loss;child_player_delivering=focus?2:1;
 for(unsigned i=0;i<4;++i){uint64_t result=0;uint32_t m=messages[i];
  int rc=se_window_message64(c,child_window_class->procedure,child_native_window.handle,m,(m==7||m==8)?0:(unsigned)focus,0,&result);if(rc){child_player_delivering=0;return rc;}
 }
 child_player_delivering=0;child_player_active=focus;fprintf(stderr,"original_player_activation focused=%d callbacks=4\\n",focus);return 0;
}
static int child_peek_message(SeCpu*c){''')
    once('uint64_t pc=c->rip,window=se_winarg(c,1),remove=se_winarg(c,4);int main_thread=turn==&main_guest_turn;',
         'uint64_t pc=c->rip,window=se_winarg(c,1),remove=se_winarg(c,4);int main_thread=turn==&main_guest_turn;\n if(main_thread&&child_player_events(c))return c->error;')
    return source
