import copy
import json
import os
from pathlib import Path
import shutil
import struct
import sys
from unittest.mock import patch
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts/python'))
from ludus_tools import behavior_cook as cook
FIXTURE=Path(__file__).with_name('fixtures')
REFERENCES=Path(__file__).with_name('reference-fixtures')
# The paired host tools are .exe files on Windows.
SUFFIX='.exe' if sys.platform=='win32' else ''
class CookTests(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.root=Path(self.temp.name).resolve()
        for path in FIXTURE.iterdir():shutil.copy(path,self.root/path.name)
    def tearDown(self):self.temp.cleanup()
    def test_closed_schema_and_numeric_boundaries(self):
        source=json.loads((self.root/'contract.json').read_text())
        for change in (lambda x:x.update(extra=1),lambda x:x['state'][0].update(min=True),
                       lambda x:x['operations'][0].update(capability=0),lambda x:x['state'][0].update(name='class'),
                       lambda x:x['operations'][0]['arguments'].append(x['operations'][0]['arguments'][0])):
            data=copy.deepcopy(source);change(data)
            (self.root/'contract.json').write_text(json.dumps(data))
            with self.assertRaises(ValueError):cook.contract(self.root/'contract.json')
    def test_imports_ignore_comments_and_require_literal_catalogs(self):
        with self.assertRaisesRegex(ValueError,'backtick'):cook.imports('local text = `require(id)`')
        self.assertEqual(cook.imports('-- require("0000000000000010")\nlocal x="require(123)"'),[])
        with self.assertRaises(ValueError):cook.imports('local id="0000000000000010"; require(id)')
        self.assertEqual(cook.imports('local x=require("0000000000000010")')[0][0],'0000000000000010')
    def test_source_escape_missing_import_and_cycles_are_rejected(self):
        source=json.loads((self.root/'package.json').read_text())
        source['programs'][0]['source']='../outside.luau'
        (self.root/'package.json').write_text(json.dumps(source))
        with self.assertRaises(ValueError):cook.package(self.root/'package.json')
        source=json.loads((FIXTURE/'package.json').read_text())
        source['programs'][0]['imports']=['0000000000000999']
        (self.root/'door.luau').write_text('--!strict\nlocal dependency=require("0000000000000999")\nreturn function() end\n')
        (self.root/'package.json').write_text(json.dumps(source))
        with self.assertRaises(ValueError):cook.package(self.root/'package.json')
        source=json.loads((FIXTURE/'package.json').read_text())
        source['programs']=[dict(asset='0000000000000010',revision=1,source='cycle_a.luau',entrypoint=False,imports=['0000000000000020']),dict(asset='0000000000000020',revision=1,source='cycle_b.luau',entrypoint=False,imports=['0000000000000010']),dict(asset='0000000000000030',revision=1,source='entry.luau',entrypoint=True,imports=[])]
        for filename,asset in [('cycle_a.luau','0000000000000020'),('cycle_b.luau','0000000000000010')]:
            (self.root/filename).write_text('--!strict\nreturn require("'+asset+'")\n')
        (self.root/'entry.luau').write_text('--!strict\nreturn function() end\n')
        (self.root/'package.json').write_text(json.dumps(source))
        with self.assertRaisesRegex(ValueError,'cycle'):cook.package(self.root/'package.json')
    def test_generator_has_multiple_native_wrappers_and_no_vm_headers(self):
        schema=cook.contract(FIXTURE/'contract.json')
        digest,header,definitions=cook.generate(schema)
        self.assertEqual(len(digest),64)
        self.assertIn('transaction.Request(200',header);self.assertIn('transaction.Request(201',header)
        self.assertNotIn('lua.h',header);self.assertNotIn('lua_State',header)
        self.assertIn('RequestSignal: (boolean)',definitions)
    def test_cook_cache_dependency_invalidation_and_failed_publication(self):
        compiler=ROOT/'out/luau-probe/host-compiler'/('luau-compile'+SUFFIX)
        analyzer=compiler.with_name('luau-analyze'+SUFFIX)
        if not compiler.is_file() or not analyzer.is_file():self.skipTest('explicit paired tool preparation required')
        profile={'version':1,'profile':cook.sha((ROOT/'config/luau_toolchain.json').read_bytes()),'compiler':cook.sha(compiler.read_bytes()),'analyzer':cook.sha(analyzer.read_bytes())}
        profile_path=self.root/'profile.json';profile_path.write_text(json.dumps(profile))
        output=self.root/'cooked'
        args=(self.root/'contract.json',self.root/'package.json',output,profile_path,compiler,analyzer)
        first=cook.cook(*args)
        with patch.object(cook.subprocess,'run',side_effect=AssertionError('cache hit invoked tools')):
            self.assertEqual(cook.cook(*args),first)
        evidence=cook.read_json(first/'evidence.json')
        helper=self.root/'helper.luau';helper.write_text(helper.read_text().replace('Offset = 0','Offset = 1'))
        second=cook.cook(*args)
        self.assertNotEqual(first,second)
        self.assertNotEqual(evidence['programs'],cook.read_json(second/'evidence.json')['programs'])
        before={name:(output/name).read_bytes() for name in ('current.json','contract.h','package.h')}
        script=self.root/'door.luau';script.write_text(script.read_text().replace('event.Amount','"wrong"'))
        with self.assertRaises(subprocess.CalledProcessError):cook.cook(*args)
        self.assertEqual(before,{name:(output/name).read_bytes() for name in before})
        profile['compiler']='0'*64;profile_path.write_text(json.dumps(profile))
        with self.assertRaisesRegex(ValueError,'paired host tools'):cook.cook(*args)
        self.assertEqual(before,{name:(output/name).read_bytes() for name in before})
    def test_long_string_imports_match_the_paired_compiler(self):
        compiler=ROOT/'out/luau-probe/host-compiler'/('luau-compile'+SUFFIX)
        analyzer=compiler.with_name('luau-analyze'+SUFFIX)
        if not compiler.is_file() or not analyzer.is_file():self.skipTest('explicit paired tool preparation required')
        profile={'version':1,'profile':cook.sha((ROOT/'config/luau_toolchain.json').read_bytes()),'compiler':cook.sha(compiler.read_bytes()),'analyzer':cook.sha(analyzer.read_bytes())}
        profile_path=self.root/'profile.json';profile_path.write_text(json.dumps(profile))
        original=(FIXTURE/'door.luau').read_text().replace('require([=[0000000000000600]=])','require("0000000000000600")')
        asset='0000000000000600'
        for literal,short in [('[[%s]]'%asset,False),('[=[%s]=]'%asset,False),('[==[\r\n%s]==]'%asset,False),('[[%s]]'%asset,True)]:
            with self.subTest(literal=literal,short=short):
                expression='require '+literal if short else 'require('+literal+')'
                self.assertEqual(cook.imports(expression),[(asset,expression.index(literal),len(expression)-(0 if short else 1))])
                # Keep the literal's own line ending; text mode would add a carriage return on Windows.
                (self.root/'door.luau').write_text(original.replace('require("'+asset+'")',expression),newline='')
                destination=cook.cook(self.root/'contract.json',self.root/'package.json',self.root/'cooked',profile_path,compiler,analyzer)
                self.assertTrue((destination/'behavior.lupack').is_file())
    def test_project_sequences_share_cooker_and_ignore_layout(self):
        compiler=ROOT/'out/luau-probe/host-compiler'/('luau-compile'+SUFFIX)
        analyzer=compiler.with_name('luau-analyze'+SUFFIX)
        if not compiler.is_file() or not analyzer.is_file():self.skipTest('explicit paired tool preparation required')
        sample=ROOT/'examples/scripted-game/behaviors'
        for name in ('contract.json','package.json','encounter.json','encounter.luau','finish.luau'):
            shutil.copy(sample/name,self.root/name)
        profile={'version':1,'profile':cook.sha((ROOT/'config/luau_toolchain.json').read_bytes()),'compiler':cook.sha(compiler.read_bytes()),'analyzer':cook.sha(analyzer.read_bytes())}
        profile_path=self.root/'profile.json';profile_path.write_text(json.dumps(profile))
        args=(self.root/'contract.json',self.root/'package.json',self.root/'cooked',profile_path,compiler,analyzer,sample.parent/'assets/catalog.json')
        first=cook.cook(*args)
        evidence=cook.read_json(first/'evidence.json')
        graph=next(p for p in evidence['programs'] if p['asset']=='0000000000000100')
        self.assertTrue(graph['maps'])
        generated = (first / graph['generated']).read_bytes()
        self.assertEqual(evidence['outputs'][graph['generated']], cook.sha(generated))
        first_span = graph['maps'][0]
        self.assertIn(b'state.Interactions += event.Amount', generated.splitlines()[first_span['compiled_line'] - 1])
        self.assertTrue(all(span['compiled_line']==span['line']+graph['first_line']-2 for span in graph['maps']))
        self.assertIn('SOURCE_SPANS',(first/'debug_maps.h').read_text())
        value=cook.read_json(self.root/'encounter.json')
        value['layout']['positions'][0]['x']+=20
        value['nodes'].reverse()
        (self.root/'encounter.json').write_text(json.dumps(value))
        with patch.object(cook.subprocess,'run',side_effect=AssertionError('layout invoked tools')):
            self.assertEqual(cook.cook(*args),first)
        next(n for n in value['nodes'] if n['kind']=='Increment')['amount']=2
        (self.root/'encounter.json').write_text(json.dumps(value))
        second=cook.cook(*args)
        self.assertNotEqual(first,second)
        before={name:(self.root/'cooked'/name).read_bytes() for name in ('current.json','contract.h','package.h','debug_maps.h')}
        schema=cook.read_json(self.root/'contract.json');schema['state'][0]['name']='WrongVocabulary'
        (self.root/'contract.json').write_text(json.dumps(schema))
        with self.assertRaisesRegex(ValueError,'sequence vocabulary'):cook.cook(*args)
        self.assertEqual(before,{name:(self.root/'cooked'/name).read_bytes() for name in before})
    def test_workspace_planning_is_read_only_and_root_bounded(self):
        from ludus_tools import behavior_workspace
        sidecar=self.root/'ludus.scripts.json'
        sidecar.write_text(json.dumps({'version':1,'name':'encounter','contract':'contract.json','package':'package.json'}))
        before={p.name:p.read_bytes() for p in self.root.iterdir() if p.is_file()}
        value=behavior_workspace.load(self.root)
        self.assertEqual(value['contract'],self.root/'contract.json')
        # macOS temporary roots commonly enter through /var -> /private/var.
        # A project-root alias must preserve canonical planning and root bounds.
        with tempfile.TemporaryDirectory() as directory:
            alias=Path(directory)/'workspace'
            alias.symlink_to(self.root,target_is_directory=True)
            self.assertEqual(behavior_workspace.load(alias)['contract'],self.root/'contract.json')
        self.assertEqual(before,{p.name:p.read_bytes() for p in self.root.iterdir() if p.is_file()})
        for change in ({'contract':'../contract.json'},{'name':'../../escaped'},{'extra':1}):
            data={'version':1,'name':'encounter','contract':'contract.json','package':'package.json'};data.update(change)
            sidecar.write_text(json.dumps(data))
            with self.assertRaises(ValueError):behavior_workspace.load(self.root)
    def test_cli_reports_controlled_manifest_errors(self):
        # The same entry point as scripts/ludus, which is a bash wrapper Windows cannot execute.
        environment=dict(os.environ,PYTHONPATH=str(ROOT/'scripts/python'))
        result=subprocess.run([sys.executable,'-m','ludus_tools','scripts','cook','--contract',str(self.root/'contract.json'),'--package',str(self.root/'package.json'),'--output',str(self.root/'cooked'),'--profile',str(self.root/'absent.json'),'--compiler',str(self.root/'absent-compiler'),'--analyzer',str(self.root/'absent-analyzer')],capture_output=True,text=True,env=environment)
        self.assertNotEqual(result.returncode,0)
        self.assertNotIn('Traceback',result.stderr)
        self.assertIn('--catalog',subprocess.run([sys.executable,'-m','ludus_tools','scripts','cook','--help'],capture_output=True,text=True,env=environment).stdout)
class ReferenceTests(unittest.TestCase):
    """Asset and World entity references: contract rules, literal checks and the package table."""
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.root=Path(self.temp.name).resolve()
        for path in REFERENCES.iterdir():shutil.copy(path,self.root/path.name)
        self.schema=json.loads((self.root/'contract.json').read_text())
    def tearDown(self):self.temp.cleanup()
    def write_contract(self,change):
        value=copy.deepcopy(self.schema);change(value)
        (self.root/'contract.json').write_text(json.dumps(value))
    def tools(self):
        compiler=ROOT/'out/luau-probe/host-compiler'/('luau-compile'+SUFFIX)
        analyzer=compiler.with_name('luau-analyze'+SUFFIX)
        if not compiler.is_file() or not analyzer.is_file():self.skipTest('explicit paired tool preparation required')
        return compiler,analyzer
    def cook(self,catalog='catalog.json'):
        compiler,analyzer=self.tools()
        profile=self.root/'profile.json'
        profile.write_text(json.dumps({'version':1,'profile':cook.sha((ROOT/'config/luau_toolchain.json').read_bytes()),'compiler':cook.sha(compiler.read_bytes()),'analyzer':cook.sha(analyzer.read_bytes())}))
        return cook.cook(self.root/'contract.json',self.root/'package.json',self.root/'cooked',profile,compiler,analyzer,
                         None if catalog is None else self.root/catalog)
    def script(self,body):
        """Replace the package by one entrypoint; the first body line is line 3."""
        (self.root/'named.luau').write_text('--!strict\nreturn function(config: Config, state: State, event: Event, api: Api)\n'+body+'\nend\n')
        value=json.loads((REFERENCES/'package.json').read_text());value['programs']=value['programs'][:1]
        (self.root/'package.json').write_text(json.dumps(value))
    def rejected(self,body):
        self.script(body)
        with self.assertRaises(cook.AuthoredError) as caught:self.cook()
        self.assertFalse((self.root/'cooked/current.json').exists())
        return caught.exception.diagnostics
    def analysis_messages(self,body):
        self.script(body)
        with patch.object(cook,'write_editor_diagnostic') as written,self.assertRaises(subprocess.CalledProcessError):self.cook()
        return [(call.args[0]['line'],call.args[0]['message']) for call in written.call_args_list]
    def test_reference_fields_are_closed_and_role_bound(self):
        cook.contract(self.root/'contract.json')
        asset={'id':9,'name':'Extra','type':'AssetRef'};entity={'id':9,'name':'Extra','type':'WorldEntityRef'}
        for change,message in (
                (lambda x:x['state'].append(asset),'limited to config/operation arguments'),
                (lambda x:x['event'].append(entity),'limited to config/operation arguments'),
                (lambda x:x['config'].append(asset),'reference default'),
                (lambda x:x['config'].append(dict(entity,default='two words')),'reference default'),
                (lambda x:x['config'].append(dict(entity,default='a'*129)),'reference default'),
                (lambda x:x['config'].append(dict(asset,default='mesh/a',kind='sound')),'asset kind must be one of'),
                (lambda x:x['config'].append(dict(asset,default='mesh/a',kind=['mesh'])),'asset kind must be one of'),
                (lambda x:x['config'].append(dict(entity,default='door/a',kind='mesh')),'unknown or missing fields'),
                (lambda x:x['operations'][0]['arguments'].append(dict(entity,default='door/a')),'unknown or missing fields'),
                (lambda x:x['config'].append({'id':9,'name':'MeshAssetRef','type':'bool','default':True}),'reserved identifier')):
            self.write_contract(change)
            with self.subTest(message=message),self.assertRaisesRegex(ValueError,message):cook.contract(self.root/'contract.json')
    def test_generated_types_expose_both_references(self):
        _,header,definitions=cook.generate(self.schema)
        for declaration in ('type AssetRef = string\n','type MaterialAssetRef = string\n','type WorldEntityRef = string\n',
                            'Finish: MaterialAssetRef,','Home: WorldEntityRef,','Paint: (WorldEntityRef,MaterialAssetRef) -> CommandResult',
                            'Attach: (AssetRef) -> CommandResult','Open: (EntityRef) -> CommandResult'):
            self.assertIn(declaration,definitions)
        for declaration in ('AssetRef Finish = {1};','EntityRef Home = {};','{1,"Finish",Kind::Asset,0,0,1,"material"}',
                            '{2,"Home",Kind::WorldEntity,0,0,1}','MakeDefaultConfig(const ReferenceBindings& references)',
                            'Paint(Transaction& transaction,EntityRef Door,AssetRef Finish)'):
            self.assertIn(declaration,header)
        editor=cook.editor_definitions(self.root/'contract.json')['definitions']
        self.assertIn('export type MaterialAssetRef = string',editor)
        self.assertIn('export type WorldEntityRef = string',editor)
        # A contract without references keeps its published definitions and package identity.
        _,header,definitions=cook.generate(cook.contract(FIXTURE/'contract.json'))
        for text in ('AssetRef','WorldEntityRef','references.h'):self.assertNotIn(text,header+definitions)
    def test_package_names_each_reference_once(self):
        first=self.cook();evidence=cook.read_json(first/'evidence.json')
        self.assertEqual(sorted((item['id'],item['kind']) for item in evidence['references']['assets']),
                         [('material/brass','material'),('material/paint','material'),('mesh/handle','mesh')])
        self.assertEqual(evidence['references']['assets'][0]['id'],'material/brass')
        self.assertEqual(evidence['references']['entities'],[
            {'id':'door/north','asset':'0'*16,'source':'config.Home','line':0,'column':0},
            {'id':'door/south','asset':'0000000000000010','source':'named.luau','line':7,'column':28}])
        data=(first/'behavior.lupack').read_bytes();table=cook.reference_table(evidence['references'])
        self.assertTrue(data.endswith(table))
        self.assertEqual(struct.unpack_from('<I',data,116)[0],len(table))
        self.assertEqual(cook.reference_table({'assets':[],'entities':[]}),b'')
        published=(first/'contract.d.luau').read_text()
        self.assertIn('type MaterialAssetRef = string',published);self.assertNotIn('<ludus:',published)
    def test_only_named_catalog_entries_change_the_cook(self):
        first=self.cook();catalog=json.loads((self.root/'catalog.json').read_text())
        catalog['resources']['material/new']={'kind':'material'}
        (self.root/'catalog.json').write_text(json.dumps(catalog))
        with patch.object(cook.subprocess,'run',side_effect=AssertionError('unrelated asset invoked tools')):
            self.assertEqual(self.cook(),first)
        before=(self.root/'cooked/current.json').read_bytes()
        del catalog['resources']['material/paint'];(self.root/'catalog.json').write_text(json.dumps(catalog))
        with self.assertRaisesRegex(cook.AuthoredError,'Unknown material asset "material/paint"'):self.cook()
        self.assertEqual((self.root/'cooked/current.json').read_bytes(),before)
    def test_unknown_assets_name_the_reference_location_and_repair(self):
        item,=self.rejected('    api.Paint(config.Home, "material/bras")')
        self.assertEqual((item['file'],item['line'],item['column']),('named.luau',3,28))
        self.assertEqual(item['message'],'Unknown material asset "material/bras". Did you mean "material/brass"?')
        item,=self.rejected('    local finish = "zzz"\n    api.Paint("door/north", finish)')
        self.assertEqual(item['line'],4)
        self.assertIn('use an ID from the content catalog (assets/catalog.json)',item['message'])
        item,=self.rejected('    api.Paint("door/north", "mesh/handle")')
        self.assertIn('is a mesh, but this reference needs a material asset ID. Choose a material.',item['message'])
        items=self.rejected('    for _, item in {"mesh/one", "mesh/two"} do\n        api.Attach(item)\n    end\n    api.Attach("mesh/three")')
        self.assertIn('Unknown asset "mesh/three"',items[-1]['message'])
        item,=self.rejected('    api.Paint("door north", "material/brass")')
        self.assertIn('"door north" is not a World entity ID',item['message'])
    def test_contract_defaults_are_checked(self):
        self.write_contract(lambda x:x['config'][0].update(default='material/none'))
        with self.assertRaisesRegex(ValueError,'Contract config Finish: Unknown material asset "material/none"'):self.cook()
    def test_missing_catalog_names_the_option(self):
        with self.assertRaisesRegex(ValueError,'Pass --catalog assets/catalog.json, or CATALOG'):self.cook(catalog=None)
        with self.assertRaisesRegex(ValueError,'Missing content catalog'):self.cook(catalog='absent.json')
        (self.root/'broken.json').write_text('{"version":2,"resources":{}}')
        with self.assertRaisesRegex(ValueError,'Invalid content catalog'):self.cook(catalog='broken.json')
    def test_hidden_names_are_rejected(self):
        item,=self.rejected('    api.Paint("door/north" :: WorldEntityRef, "material/brass")')
        self.assertEqual((item['line'],item['column']),(3,28))
        self.assertIn('Remove the cast',item['message'])
        for expression in ('"material/" .. "brass"','tostring(event.Mode)'):
            with self.subTest(expression=expression):
                messages=self.analysis_messages('    api.Paint("door/north", '+expression+')')
                self.assertEqual(messages[0][0],3)
                self.assertIn('Expected a material asset ID written as a string literal, but got string',messages[0][1])
        # References and live entities stay different types.
        self.assertTrue(self.analysis_messages('    api.Open("door/north")'))
        self.assertTrue(self.analysis_messages('    api.Paint(event.Target, "material/brass")'))
    def test_long_and_wrapped_names(self):
        names=['material/'+letter*(cook.MAX_REFERENCE_BYTES-len('material/')) for letter in 'ab']
        catalog=json.loads((self.root/'catalog.json').read_text())
        for identity in names:catalog['resources'][identity]={'kind':'material'}
        (self.root/'catalog.json').write_text(json.dumps(catalog))
        self.script('    api.Paint("door/north", if event.Mode == 1 then "'+names[0]+'" else [['+names[1]+']])')
        evidence=cook.read_json(self.cook()/'evidence.json')
        self.assertEqual({item['id'] for item in evidence['references']['assets']},{'material/brass',*names})
    def test_workspace_passes_the_catalog_only_to_asset_contracts(self):
        from ludus_tools import behavior_workspace
        sdk=self.root/'sdk/share/Ludus/behavior';(sdk/'bin').mkdir(parents=True)
        for name in ('behavior_cook.py','behavior_graph.py','profile.json','bin/luau-compile'+SUFFIX,'bin/luau-analyze'+SUFFIX):(sdk/name).write_text('')
        (self.root/'ludus.scripts.json').write_text(json.dumps({'version':1,'name':'references','contract':'contract.json','package':'package.json'}))
        arguments=behavior_workspace.arguments(self.root,self.root/'build',self.root/'sdk')
        self.assertEqual(arguments[arguments.index('--catalog')+1],str(self.root/'assets/catalog.json'))
        shutil.copy(FIXTURE/'contract.json',self.root/'contract.json')
        self.assertNotIn('--catalog',behavior_workspace.arguments(self.root,self.root/'build',self.root/'sdk'))
    def test_reference_capacity_is_reported(self):
        self.script('\n'.join(f'    api.Paint("door/{index}", "material/brass")' for index in range(cook.MAX_WORLD_ENTITY_REFERENCES)))
        with self.assertRaisesRegex(ValueError,'This one names 1 and 65; split the package'):self.cook()
if __name__=='__main__':unittest.main()
