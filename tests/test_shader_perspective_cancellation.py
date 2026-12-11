"""Run the production SSA interpolation rule against valid and near-match graphs."""
import html
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT/'nxnative/dm/third_party/ryujinx/src/Ryujinx.Graphics.Shader/Ryujinx.Graphics.Shader.csproj'
HARNESS = r'''
using System;
using System.Linq;
using System.Reflection;

static class Check
{
    static readonly Assembly Shader = Assembly.Load("Ryujinx.Graphics.Shader");
    static Type T(string name) => Shader.GetType("Ryujinx.Graphics.Shader.IntermediateRepresentation." + name, true);
    static readonly Type Operand = T("Operand"), Operation = T("Operation"), Instruction = T("Instruction");
    static readonly MethodInfo Optimize = Shader.GetType("Ryujinx.Graphics.Shader.Translation.Optimizations.Optimizer", true)
        .GetMethod("EliminateMultiplyByFragmentCoordW", BindingFlags.NonPublic | BindingFlags.Static, null, new[] { Operation }, null);
    static object E(string type, string value) => Enum.Parse(T(type), value);
    static object Inst(string name, bool fp64 = false) => Enum.ToObject(Instruction,
        Convert.ToInt64(E("Instruction", name)) | Convert.ToInt64(E("Instruction", fp64 ? "FP64" : "FP32")));
    static object Local() => Activator.CreateInstance(Operand, E("OperandType", "LocalVariable"));
    static object Constant(int value) => Activator.CreateInstance(Operand, E("OperandType", "Constant"), value);
    static object Float(float value) => Constant(BitConverter.SingleToInt32Bits(value));
    static Array Sources(params object[] sources) { var a = Array.CreateInstance(Operand, sources.Length); for (int i = 0; i < sources.Length; i++) a.SetValue(sources[i], i); return a; }
    static object Load(string variable, int component, string storage = "Input")
    {
        object dest = Local();
        var sources = variable == "UserDefined" ? Sources(Constant(Convert.ToInt32(E("IoVariable", variable))), Constant(1), Constant(component))
            : Sources(Constant(Convert.ToInt32(E("IoVariable", variable))), Constant(component));
        Activator.CreateInstance(Operation, E("Instruction", "Load"), E("StorageKind", storage), dest, sources); return dest;
    }
    static object Math(string inst, object x, object y, bool fp64 = false)
    {
        object dest = Local(); Activator.CreateInstance(Operation, Inst(inst, fp64), dest, Sources(x, y)); return dest;
    }
    static object Assignment(object value) => Operand.GetProperty("AsgOp").GetValue(value);
    static void Require(bool value, string message) { if (!value) throw new Exception(message); }
    static void Case(bool swapped, float numerator = 1f, int component = 3, string inputStorage = "Input",
        bool outer64 = false, bool inner64 = false, bool reciprocal64 = false, bool extraFactor = false, bool innerSwapped = false)
    {
        object input = Load("UserDefined", 0, inputStorage);
        object attr = extraFactor ? Math("Multiply", input, Float(2)) : input;
        object w = Load("FragmentCoord", 3);
        object inner = innerSwapped ? Math("Multiply", w, attr, inner64) : Math("Multiply", attr, w, inner64);
        // A separate W load is legitimate: identity of the SSA temporary is not required.
        object reciprocal = Math("Divide", Float(numerator), Load("FragmentCoord", component), reciprocal64);
        object result = swapped ? Math("Multiply", reciprocal, inner, outer64) : Math("Multiply", inner, reciprocal, outer64);
        object operation = Assignment(result);
        bool expected = numerator == 1f && component == 3 && inputStorage == "Input" && !outer64 && !inner64 && !reciprocal64 && !extraFactor && !innerSwapped;
        Optimize.Invoke(null, new[] { operation });
        bool copied = Operation.GetProperty("Inst").GetValue(operation).Equals(E("Instruction", "Copy"));
        Require(copied == expected, "Unexpected match, reciprocal first=" + swapped + ", numerator=" + numerator + ", expected=" + expected);
        if (copied)
        {
            Require((int)Operation.GetProperty("SourcesCount").GetValue(operation) == 1, "Copy source count");
            Require(ReferenceEquals(Operation.GetMethod("GetSource").Invoke(operation, new object[] { 0 }), input), "Wrong interpolation input");
            foreach (object old in new[] { inner, reciprocal })
            {
                var uses = Operand.GetProperty("UseOps").GetValue(old);
                Require(!(bool)uses.GetType().GetMethod("Contains").Invoke(uses, new[] { operation }), "Stale SSA use");
            }
        }
    }
    static void ExecutionPoint(string instruction, bool canMove, bool nested = false)
    {
        Type Ast(string name) => Shader.GetType("Ryujinx.Graphics.Shader.StructuredIr." + name, true);
        Type Translation(string name) => Shader.GetType("Ryujinx.Graphics.Shader.Translation." + name, true);
        Type blockType = Ast("AstBlock"), operandType = Ast("AstOperand"), operationType = Ast("AstOperation");
        object Block(string kind, object condition) =>
            Activator.CreateInstance(blockType, Enum.Parse(Ast("AstBlockType"), kind), condition);
        object AstOperand(string kind, int index = 0) => Activator.CreateInstance(operandType, E("OperandType", kind), index);
        object Op(string name, params object[] args)
        {
            Array sources = Array.CreateInstance(Ast("IAstNode"), args.Length);
            for (int i = 0; i < args.Length; i++) sources.SetValue(args[i], i);
            return Activator.CreateInstance(operationType, E("Instruction", name), sources);
        }
        void Add(object block, object node) => blockType.GetMethod("Add").Invoke(block, new[] { node });

        object parent = Block("Main", null), branch = Block("If", AstOperand("Argument"));
        object value = AstOperand("LocalVariable");
        object expression = Op(instruction, AstOperand("Argument"));
        if (nested) expression = Op("Copy", expression);
        Add(parent, Activator.CreateInstance(Ast("AstAssignment"), value, expression));
        Add(parent, branch);
        object consume = Op("Store", value);
        Add(branch, consume);

        Type aggregate = Translation("AggregateType");
        object function = Activator.CreateInstance(Ast("StructuredFunction"), parent, "main",
            Enum.ToObject(aggregate, 0), Array.CreateInstance(aggregate, 0), Array.CreateInstance(aggregate, 0));
        Type contextType = Ast("StructuredProgramContext");
        object context = System.Runtime.CompilerServices.RuntimeHelpers.GetUninitializedObject(contextType);
        contextType.GetProperty("CurrentFunction").SetValue(context, function);
        Ast("AstOptimizer").GetMethod("Optimize").Invoke(null,
            new[] { context, Enum.Parse(Translation("TargetLanguage"), "Spirv") });
        object operand = operationType.GetMethod("GetSource").Invoke(consume, new object[] { 0 });
        Require(ReferenceEquals(operand, canMove ? expression : value),
            instruction + " moved across divergent control flow");
        Require((int)blockType.GetProperty("Count").GetValue(parent) == (canMove ? 1 : 2),
            instruction + " lost its evaluation block");
    }
    static void BranchCase(string name, bool remove, params (object Taken, object Fallthrough)[] inputs)
    {
        Type block = T("BasicBlock"), phi = T("PhiNode");
        object current = Activator.CreateInstance(block, 0);
        object fallthrough = Activator.CreateInstance(block, 1);
        object target = Activator.CreateInstance(block, 2);
        object label = Activator.CreateInstance(Operand, E("OperandType", "Label"));
        block.GetProperty("Next").SetValue(current, fallthrough);
        var branch = block.GetProperty("Branch");
        branch.SetValue(current, target);
        branch.SetValue(fallthrough, target);
        var append = block.GetMethod("Append");
        append.Invoke(current, new[] { Activator.CreateInstance(Operation, E("Instruction", "BranchIfTrue"), label, Sources(Local())) });
        append.Invoke(fallthrough, new[] { Activator.CreateInstance(Operation, E("Instruction", "Branch"), label, Sources()) });
        foreach (var (taken, next) in inputs)
        {
            object merge = Activator.CreateInstance(phi, Local());
            var add = phi.GetMethod("AddSource");
            if (next != null) add.Invoke(merge, new[] { fallthrough, next });
            if (taken != null) add.Invoke(merge, new[] { current, taken });
            add.Invoke(merge, new[] { Activator.CreateInstance(block, 3), Constant(99) });
            append.Invoke(target, new[] { merge });
        }

        var pass = Shader.GetType("Ryujinx.Graphics.Shader.Translation.Optimizations.BranchElimination", true);
        bool removed = (bool)pass.GetMethod("RunPass").Invoke(null, new[] { current });
        Require(removed == remove && ReferenceEquals(branch.GetValue(current), remove ? null : target), name);
        Require(ReferenceEquals(block.GetProperty("Next").GetValue(current), fallthrough), "fallthrough edge changed");
    }

    public static void Main()
    {
        int cases = 0;
        foreach (bool swapped in new[] { false, true })
        {
            Case(swapped); cases++;
            foreach (float value in new[] { 0f, 2f, -1f, float.NaN, float.PositiveInfinity }) { Case(swapped, numerator:value); cases++; }
            foreach (int component in new[] { 0, 1, 2 }) { Case(swapped, component:component); cases++; }
            Case(swapped, inputStorage:"Output"); cases++;
            Case(swapped, outer64:true); cases++;
            Case(swapped, inner64:true); cases++;
            Case(swapped, reciprocal64:true); cases++;
            Case(swapped, extraFactor:true); cases++;
            Case(swapped, innerSwapped:true); cases++;
        }
        foreach (string instruction in new[] { "Ballot", "Shuffle", "VoteAny", "Ddx", "Ddy", "Lod", "TextureSample" })
        {
            ExecutionPoint(instruction, canMove: false);
            ExecutionPoint(instruction, canMove: false, nested: true);
        }
        ExecutionPoint("Copy", canMove: true);
        object shared = Local();
        BranchCase("no phi", true);
        BranchCase("different constants", false, (Constant(1), Constant(0)));
        BranchCase("equal constants", true, (Constant(7), Constant(7)));
        BranchCase("shared local", true, (shared, shared));
        BranchCase("distinct locals", false, (Local(), Local()));
        BranchCase("missing incoming edge", false, (shared, null));
        BranchCase("second phi differs", false, (shared, shared), (Constant(1), Constant(0)));
        Console.WriteLine("branch elimination: PASS (7 phi cases)");
        Console.WriteLine("execution point: PASS (15 AST cases)");
        Console.WriteLine("perspective cancellation: PASS (" + cases + " SSA cases)");
    }
}
'''


def require_dotnet10(dotnet):
    """Skip unsupported SDK installations before attempting a real shader build."""
    if not dotnet:
        raise unittest.SkipTest('.NET 10 SDK unavailable; set DOTNET to run the SSA harness')
    try:
        sdks = subprocess.run([dotnet, '--list-sdks'], capture_output=True, text=True,
                              check=True, timeout=30)
        roots = [Path(match.group(1)).parent for line in sdks.stdout.splitlines()
                 if (match := re.match(r'^10\.[^ ]+ \[(.+)\]$', line))]
        if not roots:
            raise unittest.SkipTest('.NET 10 SDK is required for the SSA harness')
        if not any(list((root / 'packs/Microsoft.NETCore.App.Ref').glob(
                '10.*/ref/net10.0/System.Runtime.dll')) for root in roots):
            raise unittest.SkipTest('.NET 10 reference assemblies are required')
        runtimes = subprocess.run([dotnet, '--list-runtimes'], capture_output=True,
                                  text=True, check=True, timeout=30)
        if not any(line.startswith('Microsoft.NETCore.App 10.')
                   for line in runtimes.stdout.splitlines()):
            raise unittest.SkipTest('.NET 10 runtime is required for the SSA harness')
    except (OSError, subprocess.SubprocessError) as error:
        raise unittest.SkipTest('Unable to query the .NET installation: ' + type(error).__name__) from error


class DotnetPrerequisitesTests(unittest.TestCase):
    def test_missing_executable_skips(self):
        with self.assertRaises(unittest.SkipTest):
            require_dotnet10(None)

    def test_older_sdk_skips_without_starting_a_build(self):
        result = subprocess.CompletedProcess([], 0, '8.0.408 [/sdk]\n')
        with mock.patch.object(subprocess, 'run', return_value=result) as run:
            with self.assertRaises(unittest.SkipTest):
                require_dotnet10('dotnet')
        self.assertEqual(run.call_count, 1)
        self.assertEqual(run.call_args.args[0][-1], '--list-sdks')

    def test_missing_reference_pack_skips(self):
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.CompletedProcess([], 0, '10.0.100 [' + str(Path(directory)/'sdk') + ']\n')
            with mock.patch.object(subprocess, 'run', return_value=result):
                with self.assertRaises(unittest.SkipTest):
                    require_dotnet10('dotnet')

    def test_runtime_is_checked_after_the_reference_pack(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            reference = root/'packs/Microsoft.NETCore.App.Ref/10.0.0/ref/net10.0/System.Runtime.dll'
            reference.parent.mkdir(parents=True)
            reference.touch()
            sdk = subprocess.CompletedProcess([], 0, '10.0.100 [' + str(root/'sdk') + ']\n')
            old = subprocess.CompletedProcess([], 0, 'Microsoft.NETCore.App 8.0.0 [/runtime]\n')
            valid = subprocess.CompletedProcess([], 0, 'Microsoft.NETCore.App 10.0.0 [/runtime]\n')
            with mock.patch.object(subprocess, 'run', side_effect=[sdk, old]):
                with self.assertRaises(unittest.SkipTest):
                    require_dotnet10('dotnet')
            with mock.patch.object(subprocess, 'run', side_effect=[sdk, valid]):
                require_dotnet10('dotnet')

    def test_unusable_installation_skips(self):
        with mock.patch.object(subprocess, 'run', side_effect=OSError('unavailable')):
            with self.assertRaises(unittest.SkipTest):
                require_dotnet10('dotnet')


class PerspectiveCancellationTests(unittest.TestCase):
    def test_production_ssa_rule(self):
        dotnet = os.environ.get('DOTNET') or shutil.which('dotnet')
        require_dotnet10(dotnet)
        with tempfile.TemporaryDirectory(prefix='nx2a_interp_') as directory:
            work = Path(directory)
            project = work/'Check.csproj'
            project.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
                               '<TargetFramework>net10.0</TargetFramework><Nullable>disable</Nullable>'
                               '</PropertyGroup><ItemGroup><ProjectReference Include="' + html.escape(str(PROJECT), quote=True) +
                               '" /></ItemGroup></Project>', encoding='utf-8')
            (work/'Program.cs').write_text(HARNESS, encoding='utf-8')
            result = subprocess.run([dotnet, 'build', str(project), '-c', 'Release', '--artifacts-path', str(work/'artifacts'),
                                     '-p:NuGetAudit=false', '--nologo', '-v:q'], capture_output=True, text=True, errors='replace', timeout=180)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            dll = work/'artifacts/bin/Check/release/Check.dll'
            result = subprocess.run([dotnet, str(dll)], capture_output=True, text=True, errors='replace', timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('perspective cancellation: PASS (30 SSA cases)', result.stdout)
            self.assertIn('execution point: PASS (15 AST cases)', result.stdout)
            self.assertIn('branch elimination: PASS (7 phi cases)', result.stdout)
