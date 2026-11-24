"""Bounded HOST compiler invocations; no guest state or compiler semantics."""
import ast
import secrets
import subprocess


def run_owned_compile(args, log, timeout):
    """Rely on --rm after a normal return; clean up only an interrupted CLI.

    A synchronous docker/podman run with --rm already waits for removal. An
    additional rm can block on the runtime database and must not replace a
    completed compiler's result. A killed CLI can leave its container alive.
    """
    if args[:2] != ['docker', 'run'] or '--rm' not in args:
        raise ValueError('owned compiler requires docker run --rm')
    if any(a == '--name' or a.startswith('--name=') for a in args[2:]):
        raise ValueError('compiler container identity must be generated here')
    name = 'se64-body-compile-' + secrets.token_hex(6)
    owned = args[:2] + ['--name', name] + args[2:]
    try:
        return subprocess.run(owned, stdout=log, stderr=subprocess.STDOUT,
                              timeout=timeout)
    except BaseException as primary:
        try:
            subprocess.run(['docker', 'rm', '-f', name],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           timeout=15, check=False)
        except BaseException as cleanup:
            if hasattr(primary, 'add_note'):
                primary.add_note('owned compiler cleanup also failed: ' +
                                 type(cleanup).__name__)
        raise


def compiler_cleanup_recipe(script):
    """Patch only the known HOST coordinator helper in an owned staged copy."""
    replacement = 'from host_compile64 import run_owned_compile'
    tree = ast.parse(script)
    matches = [n for n in tree.body
               if isinstance(n, ast.FunctionDef) and n.name == 'run_owned_compile']
    imports = [n for n in tree.body if isinstance(n, ast.ImportFrom) and
               n.module == 'host_compile64' and n.level == 0 and
               any(a.name == 'run_owned_compile' and a.asname is None for a in n.names)]
    if imports:
        if len(imports) != 1 or matches:
            raise ValueError('ambiguous owned compiler helper import')
        return script
    if len(matches) != 1:
        raise ValueError('unrecognized owned compiler helper count')
    node = matches[0]
    if ([a.arg for a in node.args.args] != ['args', 'log', 'timeout'] or
            node.args.vararg or node.args.kwarg or node.args.kwonlyargs or
            node.args.posonlyargs or node.args.defaults or node.decorator_list):
        raise ValueError('unrecognized owned compiler helper signature')
    lines = script.splitlines(keepends=True)
    original = ''.join(lines[node.lineno - 1:node.end_lineno])
    required = ("name='se64-body-compile-'+secrets.token_hex(6)",
                'owned=args[:2]+[\'--name\',name]+args[2:]',
                'return subprocess.run(owned,stdout=log,stderr=subprocess.STDOUT,timeout=timeout)',
                'finally:', "subprocess.run(['docker','rm','-f',name]")
    if not all(piece in original for piece in required):
        raise ValueError('unrecognized owned compiler helper implementation')
    lines[node.lineno - 1:node.end_lineno] = [replacement + '\n']
    result = ''.join(lines)
    ast.parse(result)
    return result
