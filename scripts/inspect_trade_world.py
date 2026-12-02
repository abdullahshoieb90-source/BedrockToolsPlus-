#!/usr/bin/env python3
"""Inspect saved villager trade fields in an exported Bedrock world.

Research only. Reads a COPY of the database extracted from an .mcworld/ZIP file;
LevelDB may create or modify files in that temporary copy. Never point it at an
open/live world directory. Output is evidence, not a never-traded detector, ABI,
or proof that modifying a villager is safe. Requires amulet-leveldb and
amulet-nbt. Modern actorprefix storage only; older formats may not be seen.
"""
import argparse
import json
import sys
import tempfile
from pathlib import Path, PurePosixPath
from zipfile import ZipFile, BadZipFile

MAX_DATABASE_BYTES = 512 * 1024 * 1024
MAX_DATABASE_FILES = 5000
MAX_ACTOR_BYTES = 16 * 1024 * 1024
PREFIX = b'actorprefix'


def extract_database(archive, destination):
    """Extract only direct children of one db/ folder to a temporary directory."""
    with ZipFile(archive) as world:
        candidates = []
        for info in world.infolist():
            # Reject ambiguous names rather than allowing traversal or Windows paths.
            path = PurePosixPath(info.filename)
            if '\\' in info.filename or path.is_absolute() or '..' in path.parts:
                raise ValueError('unsafe archive path')
            if info.is_dir() or len(path.parts) < 2 or path.parts[-2] != 'db':
                continue
            if ((info.external_attr >> 16) & 0o170000) == 0o120000:
                raise ValueError('database entry is a symbolic link')
            candidates.append((path.parts[:-1], path.name, info))
        if not candidates or len(candidates) > MAX_DATABASE_FILES:
            raise ValueError('missing database or too many database files')
        roots = {root for root, _, _ in candidates}
        if len(roots) != 1:
            raise ValueError('multiple database directories in archive')
        names = [name for _, name, _ in candidates]
        if len(set(names)) != len(names) or 'CURRENT' not in names:
            raise ValueError('duplicate names or missing LevelDB CURRENT')
        if sum(info.file_size for _, _, info in candidates) > MAX_DATABASE_BYTES:
            raise ValueError('database exceeds size limit')
        destination.mkdir()
        for _, name, info in candidates:
            # basename only, with a strict limit even if a malformed ZIP lies.
            with world.open(info) as src, (destination / name).open('xb') as dst:
                left = info.file_size
                while left:
                    data = src.read(min(left, 1024 * 1024))
                    if not data:
                        raise ValueError('truncated archive member')
                    dst.write(data)
                    left -= len(data)
                if src.read(1):
                    raise ValueError('archive member larger than declared')


def scalar(tag):
    """Return an NBT integer/string scalar or None, without coercing others."""
    if hasattr(tag, 'py_int'):
        return int(tag.py_int)
    if hasattr(tag, 'py_str'):
        return str(tag.py_str)
    return None


def summarize_actor(tag, key, nbt):
    if not isinstance(tag, nbt.CompoundTag):
        raise ValueError('actor is not a compound')
    entity_type = scalar(tag.get('identifier'))
    if entity_type not in ('minecraft:villager', 'minecraft:villager_v2'):
        return None
    record = {'storage_key': key[len(PREFIX):].hex(), 'identifier': entity_type}
    for field in ('UniqueID', 'TradeExperience', 'TradeTier', 'TradeTablePath',
                  'Riches', 'ConvertedFromVillagerV1'):
        value = scalar(tag.get(field))
        if value is not None:
            record[field] = value
    offers = tag.get('Offers')
    if isinstance(offers, nbt.CompoundTag):
        recipes = offers.get('Recipes')
        if isinstance(recipes, nbt.ListTag):
            record['recipe_count'] = len(recipes)
            record['recipe_counters'] = []
            for recipe in recipes:
                counters = {}
                if isinstance(recipe, nbt.CompoundTag):
                    for field in ('uses', 'maxUses', 'traderExp', 'rewardExp'):
                        value = scalar(recipe.get(field))
                        if isinstance(value, int):
                            counters[field] = value
                record['recipe_counters'].append(counters)
        else:
            record['offers_format'] = 'Recipes missing or not a list'
    elif offers is not None:
        record['offers_format'] = 'Offers is not a compound'
    else:
        record['offers_format'] = 'Offers absent'
    return record


def inspect_world(archive):
    # Imported lazily so archive safety tests and --help do not need packages.
    import leveldb
    import amulet_nbt as nbt
    with tempfile.TemporaryDirectory(prefix='trade-world-') as temp:
        db_path = Path(temp) / 'db'
        extract_database(archive, db_path)
        try:
            db = leveldb.LevelDB(str(db_path), False)
        except leveldb.LevelDBException as exc:
            raise ValueError('could not open copied LevelDB: ' + str(exc)) from exc
        actors, errors, visited = [], 0, 0
        try:
            # A strict prefix range; a key beginning with actorprefix belongs here.
            for key, value in db.iterate(PREFIX, b'actorprefiy'):
                if not key.startswith(PREFIX):
                    continue
                visited += 1
                if len(key) != len(PREFIX) + 8 or len(value) > MAX_ACTOR_BYTES:
                    errors += 1
                    continue
                try:
                    context = nbt.ReadContext()
                    obj = nbt.load(value, compressed=False, little_endian=True,
                                   string_decoder=nbt.utf8_escape_decoder, read_context=context)
                    if context.offset != len(value):
                        raise ValueError('actor record has trailing bytes')
                    result = summarize_actor(obj.tag, key, nbt)
                    if result is not None:
                        actors.append(result)
                except Exception:
                    # Do not mistake unparseable data for an absent villager.
                    errors += 1
        except leveldb.LevelDBException as exc:
            raise ValueError('could not iterate copied LevelDB: ' + str(exc)) from exc
        finally:
            db.close()
    return {'actorprefix_records': visited, 'unreadable_actor_records': errors,
            'villagers': actors,
            'warning': 'Saved data only; absent records or zero values do not prove never traded. '
                       'Storage keys and IDs may change or be reused; old storage is not scanned.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('world', type=Path, help='exported .mcworld or ZIP; never a live world folder')
    args = parser.parse_args()
    if not args.world.is_file():
        parser.error('expected an exported world archive, not a live world directory')
    try:
        result = inspect_world(args.world)
    except ImportError as exc:
        parser.error('requires amulet-leveldb and amulet-nbt: ' + str(exc))
    except (OSError, BadZipFile, ValueError, RuntimeError) as exc:
        print('error: ' + str(exc), file=sys.stderr)
        return 1
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
