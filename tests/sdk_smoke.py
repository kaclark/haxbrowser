"""Optional interoperability check with the Python MCP SDK and a running test profile."""
import asyncio
from pathlib import Path
import os
import sys

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client


async def check(profile):
    cmd = Path(__file__).resolve().parents[1] / "haxmcp"
    env = {k: os.environ[k] for k in ("XDG_RUNTIME_DIR",) if k in os.environ}
    params = StdioServerParameters(command=str(cmd), args=["--profile", profile], env=env)
    async with stdio_client(params) as streams, ClientSession(*streams) as session:
        init = await session.initialize()
        assert init.serverInfo.name == "haxbrowser"
        tools = await session.list_tools()
        print(init.protocolVersion, len(tools.tools), "tools")
        assert "evaluate" not in {t.name for t in tools.tools}
        for name in ["tabs", "wait", "snapshot", "screenshot"]:
            result = await session.call_tool(name, {})
            assert not result.isError, result
            assert result.content[0].type == ("image" if name == "screenshot" else "text")
            print(name, "OK")


if __name__ == "__main__":
    asyncio.run(check(sys.argv[1]))
