#!/usr/bin/env python3
"""Virtual-controller-only menu schedule for the supervisor's bounded HOST test.

Occurrence numbers must be selected from actual original menu observations.
This does not launch a game, inject guest state or assert menu acceptance.
"""
import argparse

def schedule(new_occurrence,yes_occurrence,delay=120,hold=8,wake_occurrence=None,yes_delay=None,yes_menu="MessageBoxMenu"):
    if min(new_occurrence,yes_occurrence,delay,hold)<1:
        raise ValueError('positive occurrences/delay/hold required')
    if wake_occurrence is not None and (wake_occurrence<1 or wake_occurrence>=new_occurrence):
        raise ValueError('wake occurrence must precede NEW')
    if yes_delay is None:yes_delay=delay
    if yes_menu not in ('MainMenu','MessageBoxMenu') or yes_delay<1:
        raise ValueError('known Yes trigger menu and positive delay required')
    if yes_menu=='MainMenu' and yes_occurrence==new_occurrence and yes_delay<=delay+hold:
        raise ValueError('Yes must follow the complete NEW press/release')
    rules=[]
    targets=[]
    if wake_occurrence is not None:targets.append(('MainMenu',wake_occurrence,delay))
    targets += [('MainMenu',new_occurrence,delay),(yes_menu,yes_occurrence,yes_delay)]
    for menu,occurrence,at in targets:
        rules.extend((f'menu_show:{menu}#{occurrence}+{at}:XINPUT_A:1',
                      f'menu_show:{menu}#{occurrence}+{at+hold}:XINPUT_A:0'))
    return ','.join(rules)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--new-occurrence',type=int,required=True)
    p.add_argument('--yes-occurrence',type=int,required=True)
    p.add_argument('--wake-occurrence',type=int)
    p.add_argument('--delay',type=int,default=120)
    p.add_argument('--hold',type=int,default=8)
    p.add_argument('--yes-delay',type=int,help='independent confirmation delay from its observed trigger')
    p.add_argument('--yes-menu',choices=('MainMenu','MessageBoxMenu'),default='MessageBoxMenu')
    a=p.parse_args()
    print(schedule(a.new_occurrence,a.yes_occurrence,a.delay,a.hold,a.wake_occurrence,a.yes_delay,a.yes_menu))
