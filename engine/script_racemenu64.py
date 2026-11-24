#!/usr/bin/env python3
"""Unattended RaceSexMenu script for SE64_SCRIPT_EVENTS. Menu observations key every keystroke.

Sequence: keep the default preset (no navigation keys), press Done (SDL_21 = R),
type a fixed US-ASCII name, accept it with Enter, then accept the confirm
message box. Nothing here writes guest state or claims pixels; se_script_observe64
delivers originals menu messages only. Original field limit: 26 characters.
"""
import argparse
import json

from script_text64 import key_events

FLOWS = ('name-then-finish', 'finish-then-name')
MENUS = ('MainMenu', 'LoadingMenu', 'MessageBoxMenu', 'RaceSexMenu')
ACCEPT_KEYS = ('DIK_RETURN', 'DIK_SPACE', 'DIK_TAB', 'DIK_ESCAPE')
NAME_MAX = 26   # original racesex_menu.swf text-field limit
RULE_CAP = 256  # script_events64.h SE_SCRIPT_CAP64


def _positive_int(value, name):
    if type(value) is not int or value < 1:
        raise ValueError('%s must be a positive integer' % name)
    return value


def _nonnegative_int(value, name):
    if type(value) is not int or value < 0:
        raise ValueError('%s must be a non-negative integer' % name)
    return value


def _rule(event, menu, occurrence, delay, token, down):
    return 'menu_%s:%s#%d+%d:%s:%d' % (event, menu, occurrence, delay, token, down)


def race_script(text='Prisoner', flow='name-then-finish', race_occurrence=1,
                box_occurrence=1, done_delay=120, done_spacing=4, name_delay=180,
                spacing=6, enter_pad=12, accept_spacing=4, box_delay=12,
                box_spacing=4, accept_key='DIK_RETURN'):
    """One SE64_SCRIPT_EVENTS line; delays are Present counts after an observed menu event.

    name-then-finish: done+typed name+Enter keyed on menu_show:RaceSexMenu#race_occurrence,
    confirm-box Enter on menu_show:MessageBoxMenu#box_occurrence.
    finish-then-name: done keyed on RaceSexMenu show, box Enter on menu_show:MessageBoxMenu,
    typed name+Enter keyed on menu_hide:MessageBoxMenu#box_occurrence.
    Occurrance numbers must come from an actual run's observation log.
    """
    if flow not in FLOWS:
        raise ValueError('Unknown flow %r; use one of %s' % (flow, ','.join(FLOWS)))
    if accept_key not in ACCEPT_KEYS:
        raise ValueError('Unknown accept key %r; use one of %s' % (accept_key, ','.join(ACCEPT_KEYS)))
    for name, value in (('race_occurrence', race_occurrence), ('box_occurrence', box_occurrence)):
        _positive_int(value, name)
    for name, value in (('done_delay', done_delay), ('done_spacing', done_spacing),
                        ('name_delay', name_delay), ('spacing', spacing),
                        ('enter_pad', enter_pad), ('accept_spacing', accept_spacing),
                        ('box_delay', box_delay), ('box_spacing', box_spacing)):
        _nonnegative_int(value, name)
    if spacing < 1:
        raise ValueError('spacing must keep down/up pairs apart')
    if type(text) is not str or not 1 <= len(text) <= NAME_MAX:
        raise ValueError('Name must be 1..26 printable US ASCII characters')
    transitions = key_events(text)  # raises for non-printable or non-US-ASCII
    rules = [
        _rule('show', 'RaceSexMenu', race_occurrence, done_delay, 'SDL_21', 1),
        _rule('show', 'RaceSexMenu', race_occurrence, done_delay + done_spacing, 'SDL_21', 0),
    ]
    letters = name_delay
    enter = letters + len(transitions) * spacing + enter_pad
    if flow == 'name-then-finish':
        trigger = ('show', 'RaceSexMenu', race_occurrence)
        rules += [_rule('show', 'MessageBoxMenu', box_occurrence, box_delay, accept_key, 1),
                   _rule('show', 'MessageBoxMenu', box_occurrence, box_delay + box_spacing, accept_key, 0)]
    else:
        trigger = ('hide', 'MessageBoxMenu', box_occurrence)
        rules = rules[:2] + [
            _rule('show', 'MessageBoxMenu', box_occurrence, box_delay, accept_key, 1),
            _rule('show', 'MessageBoxMenu', box_occurrence, box_delay + box_spacing, accept_key, 0),
        ] + rules[2:]
    event, menu, occurrence = trigger
    for i, (scancode, down) in enumerate(transitions):
        rules.append(_rule(event, menu, occurrence, letters + i * spacing, 'SDL_%d' % scancode, down))
    rules += [_rule(event, menu, occurrence, enter, accept_key, 1),
              _rule(event, menu, occurrence, enter + accept_spacing, accept_key, 0)]
    if len(rules) > RULE_CAP:
        raise ValueError('Rule count %d exceeds SE_SCRIPT_CAP64=%d' % (len(rules), RULE_CAP))
    # Independent balance guard: a held key across the script would stick the
    # original's buffered keyboard state, so ordering is checked literally.
    held = set()
    for rule in rules:
        parts = rule.split(':')
        key = parts[2]
        down = int(parts[3])
        if down:
            if key in held:
                raise ValueError('Unbalanced script: %s pressed twice' % key)
            held.add(key)
        else:
            if key not in held:
                raise ValueError('Unbalanced script: %s released while up' % key)
            held.remove(key)
    if held:
        raise ValueError('Unbalanced script: %s never released' % sorted(held))
    return ','.join(rules)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--text', default='Prisoner', help='fixed name, at most 26 printable US ASCII characters')
    p.add_argument('--flow', default=FLOWS[0], choices=FLOWS)
    p.add_argument('--race-occurrence', type=int, default=1)
    p.add_argument('--box-occurrence', type=int, default=1)
    p.add_argument('--done-delay', type=int, default=120)
    p.add_argument('--name-delay', type=int, default=180)
    p.add_argument('--spacing', type=int, default=6)
    p.add_argument('--enter-pad', type=int, default=12)
    p.add_argument('--box-delay', type=int, default=12)
    p.add_argument('--accept-key', default='DIK_RETURN', choices=ACCEPT_KEYS)
    p.add_argument('--rules-json', action='store_true')
    a = p.parse_args()
    try:
        line = race_script(a.text, a.flow, a.race_occurrence, a.box_occurrence,
                           a.done_delay, 4, a.name_delay, a.spacing, a.enter_pad,
                           4, a.box_delay, 4, a.accept_key)
        print(json.dumps(line.split(',')) if a.rules_json else line)
    except ValueError as e:
        p.error(str(e))


if __name__ == '__main__':
    main()
