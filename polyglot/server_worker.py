"""One bounded solver job. Input contains only confirmed training pairs and requested temperatures."""

import asyncio
import json
import sys

from . import predict


async def run_worker(operation, training, *targets):
    proc = await asyncio.create_subprocess_exec(
        sys.executable,
        "-m",
        "polyglot.server_worker",
        stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.DEVNULL,
    )
    try:
        data = json.dumps([operation, training, targets]).encode()
        out, _ = await asyncio.wait_for(proc.communicate(data), 25)
        if proc.returncode:
            raise ValueError("prediction worker unavailable")
        result = json.loads(out)
        if "error" in result:
            raise ValueError(result["error"])
        return result["result"]
    except TimeoutError:
        if operation == "solve":
            return {"status": "ABSTAIN", "reason": "Search time limit reached.", "next_temperature": None}
        raise ValueError("matcher search time limit reached") from None
    finally:
        if proc.returncode is None:
            proc.kill()
            await proc.wait()


if __name__ == "__main__":
    op, train, args = json.load(sys.stdin)
    train = {int(t): pair for t, pair in train.items()}
    try:
        if op == "solve":
            result = predict.solve(train, *args)
        elif op == "matcher":
            result = predict.build_matcher(train, *args).hex()
        else:
            raise ValueError("unsupported operation")
        print(json.dumps({"result": result}))
    except ValueError as err:
        print(json.dumps({"error": str(err)}))
