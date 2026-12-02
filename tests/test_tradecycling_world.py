"""Safety and synthetic tests for the offline world snapshot inspector."""
import hashlib
import importlib.util
import io
from pathlib import Path
import tempfile
import unittest
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('trade_world', ROOT / 'scripts/inspect_trade_world.py')
world = importlib.util.module_from_spec(spec)
spec.loader.exec_module(world)
try:
    import amulet_nbt as nbt
    import leveldb
except ImportError:
    nbt = leveldb = None


def archive(entries):
    data = io.BytesIO()
    with ZipFile(data, 'w') as z:
        for name, content in entries:
            z.writestr(name, content)
    data.seek(0)
    return data


class ArchiveSafetyTest(unittest.TestCase):
    def test_only_database_is_extracted(self):
        with tempfile.TemporaryDirectory() as temp:
            db = Path(temp) / 'db'
            source = archive([('world/db/CURRENT', b'CURRENT'),
                              ('world/db/000001.ldb', b'data'),
                              ('world/level.dat', b'private')])
            world.extract_database(source, db)
            self.assertEqual(sorted(p.name for p in db.iterdir()), ['000001.ldb', 'CURRENT'])
            self.assertEqual((db / '000001.ldb').read_bytes(), b'data')

    def test_rejects_unsafe_or_ambiguous_archives(self):
        examples = [
            [('db/CURRENT', b'x'), ('../bad', b'x')],
            [('db/CURRENT', b'x'), ('db\\00001.ldb', b'x')],
            [('/db/CURRENT', b'x')],
            [('first/db/CURRENT', b'x'), ('second/db/CURRENT', b'x')],
            [('db/000001.ldb', b'x')],
        ]
        for example in examples:
            with self.subTest(example=example), tempfile.TemporaryDirectory() as temp:
                with self.assertRaises(ValueError):
                    world.extract_database(archive(example), Path(temp) / 'db')

    def test_rejects_symlink_and_large_declared_data(self):
        from zipfile import ZipInfo
        data = io.BytesIO()
        with ZipFile(data, 'w') as z:
            z.writestr('db/CURRENT', b'current')
            symlink = ZipInfo('db/link')
            symlink.create_system = 3
            symlink.external_attr = 0o120777 << 16
            z.writestr(symlink, '../elsewhere')
        data.seek(0)
        with tempfile.TemporaryDirectory() as temp, self.assertRaises(ValueError):
            world.extract_database(data, Path(temp) / 'db')
        old_limit = world.MAX_DATABASE_BYTES
        try:
            world.MAX_DATABASE_BYTES = 2
            with tempfile.TemporaryDirectory() as temp, self.assertRaises(ValueError):
                world.extract_database(archive([('db/CURRENT', b'long')]), Path(temp) / 'db')
        finally:
            world.MAX_DATABASE_BYTES = old_limit


@unittest.skipIf(nbt is None or leveldb is None, 'optional Bedrock LevelDB/NBT dependencies not installed')
class SyntheticWorldTest(unittest.TestCase):
    def test_copied_database_with_synthetic_actors_and_no_mutation_of_archive(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            db = leveldb.LevelDB(str(root / 'source_db'), True)
            record = nbt.CompoundTag({
                'identifier': nbt.StringTag('minecraft:villager_v2'),
                'UniqueID': nbt.LongTag(123),
                'TradeExperience': nbt.IntTag(0),
                'TradeTier': nbt.IntTag(1),
                'Riches': nbt.IntTag(21),
                'Offers': nbt.CompoundTag({'Recipes': nbt.ListTag([
                    nbt.CompoundTag({'uses': nbt.IntTag(2), 'maxUses': nbt.IntTag(8)})
                ])}),
                'CustomName': nbt.StringTag('do not emit this'),
            })
            db.put(world.PREFIX + b'12345678', nbt.NamedTag(record).to_nbt(compressed=False, little_endian=True))
            db.put(world.PREFIX + b'abcdefgh', b'not NBT')
            db.put(world.PREFIX + b'badtrail', nbt.NamedTag(record).to_nbt(
                compressed=False, little_endian=True) + b'extra')
            other = nbt.CompoundTag({'identifier': nbt.StringTag('minecraft:cow')})
            db.put(world.PREFIX + b'87654321', nbt.NamedTag(other).to_nbt(compressed=False, little_endian=True))
            db.close()
            path = root / 'world.mcworld'
            with ZipFile(path, 'w') as z:
                for member in (root / 'source_db').iterdir():
                    if member.is_file():
                        z.write(member, 'db/' + member.name)
            before = hashlib.sha256(path.read_bytes()).digest()
            result = world.inspect_world(path)
            self.assertEqual(before, hashlib.sha256(path.read_bytes()).digest())
            self.assertEqual(result['actorprefix_records'], 4)
            self.assertEqual(result['unreadable_actor_records'], 2)
            self.assertEqual(len(result['villagers']), 1)
            villager = result['villagers'][0]
            self.assertEqual(villager['UniqueID'], 123)
            self.assertEqual(villager['TradeExperience'], 0)
            self.assertEqual(villager['Riches'], 21)
            self.assertEqual(villager['recipe_count'], 1)
            self.assertEqual(villager['recipe_counters'], [{'uses': 2, 'maxUses': 8}])
            self.assertNotIn('do not emit this', str(result))


if __name__ == '__main__':
    unittest.main()
