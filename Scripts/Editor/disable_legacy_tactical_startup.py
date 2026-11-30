"""Disconnect the legacy tactical smoke test from the normal game startup.

Run from Unreal Editor's Python console or a PythonScript commandlet. The
startup fade and Alice component lookup stay connected. Legacy tactical nodes
remain in the graph for dedicated tests, but no longer start an encounter on
BeginPlay while the level flow is still in the menu/exploration phases.
"""

import json
import shutil
from datetime import datetime
from pathlib import Path

import unreal


ASSET_PATH = '/Game/Aesir/Framework/BP_AesirGameMode'


def disable_legacy_tactical_startup():
    blueprint = unreal.load_asset(ASSET_PATH)
    if blueprint is None:
        raise RuntimeError(f'Missing Blueprint: {ASSET_PATH}')
    editor = unreal.BlueprintEditorLibrary
    pins = unreal.BlueprintGraphPinLibrary
    graph = editor.find_event_graph(blueprint)
    nodes = {
        node.get_name(): node
        for node in unreal.ObjectIterator(unreal.K2Node)
        if node.get_outer() == graph
    }
    source = nodes['K2Node_VariableSet_1']
    target = nodes['K2Node_CallFunction_28']
    if editor.get_node_title(source) != 'Set AliceOrderComponent' or editor.get_node_title(target) != 'BeginEncounter':
        raise RuntimeError('The startup graph has changed; inspect it before editing.')
    source_pin = editor.find_then_pin(source)
    target_pin = editor.find_execute_pin(target)

    def reachable_from_begin_play():
        pending = [node for node in nodes.values() if editor.get_node_title(node) == 'Event BeginPlay']
        visited = set()
        while pending:
            node = pending.pop()
            if node.get_name() in visited:
                continue
            visited.add(node.get_name())
            for pin in editor.list_output_pins(node):
                if str(pins.get_pin_type_display_string(pin)) == 'Exec':
                    pending.extend(pins.get_owning_node(link) for link in pins.list_connected_pins(pin))
        return visited

    connected = any(pins.is_same_native_pin(link, target_pin) for link in pins.list_connected_pins(source_pin))
    backup = None
    if connected:
        asset_file = Path(unreal.Paths.project_content_dir()) / 'Aesir/Framework/BP_AesirGameMode.uasset'
        backup = Path(unreal.Paths.project_saved_dir()) / 'Companion' / 'BeforeLegacyStartupFix' / datetime.now().strftime('%Y%m%d-%H%M%S-%f') / asset_file.name
        backup.parent.mkdir(parents=True, exist_ok=False)
        shutil.copy2(asset_file, backup)
        if not pins.break_single_pin_link(source_pin, target_pin):
            raise RuntimeError('Could not disconnect the legacy startup test.')

    reachable = reachable_from_begin_play()
    if source.get_name() not in reachable or 'K2Node_CallFunction_52' not in reachable:
        raise RuntimeError('The startup fade or Alice component initialization was disconnected.')
    if target.get_name() in reachable:
        raise RuntimeError('BeginPlay still starts an encounter through another path.')
    if not editor.compile_blueprint(blueprint):
        raise RuntimeError('The modified Blueprint failed compilation.')
    if connected and not unreal.EditorAssetLibrary.save_loaded_asset(blueprint, only_if_is_dirty=False):
        raise RuntimeError('Could not save the modified Blueprint.')
    result = {
        'changed': connected,
        'backup': str(backup) if backup else None,
        'startup_fade_preserved': True,
        'alice_component_initialization_preserved': True,
        'begin_play_starts_encounter': False,
        'blueprint_compiled': True,
    }
    output = Path(unreal.Paths.project_saved_dir()) / 'Companion' / 'legacy_startup_fix.json'
    output.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
    unreal.log('LEGACY_TACTICAL_STARTUP_FIX ' + json.dumps(result, ensure_ascii=False))
    return result


if __name__ == '__main__':
    disable_legacy_tactical_startup()
