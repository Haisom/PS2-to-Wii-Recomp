"""Optional end-to-end MCP test with a synthetic client. No model or credentials required."""
import asyncio
from pathlib import Path
import sys
import tempfile

from mcp import ClientSession, StdioServerParameters, types
from mcp.client.stdio import stdio_client

BRIDGE = Path(__file__).resolve().parents[1] / "tools/ai_bridge.py"


async def verify(*args, sampling=False):
    calls = []

    async def reply(context, params):
        calls.append(params)
        return types.CreateMessageResult(
            role="assistant", content=types.TextContent(type="text", text="synthetic reply"), model="fake")

    launch = StdioServerParameters(command=sys.executable, args=["-I", "-B", str(BRIDGE), "--stdio", *args])
    async with stdio_client(launch) as streams:
        async with ClientSession(*streams, sampling_callback=reply if sampling else None) as client:
            await client.initialize()
            prompts = await client.list_prompts()
            assert [p.name for p in prompts.prompts] == ["recomp_review"]
            question = {"question": "Check synthetic translation"}
            template = await client.get_prompt("recomp_review", arguments=question)
            message = template.messages[0].content.text
            assert question["question"] in message
            tools = await client.list_tools()
            names = {t.name for t in tools.tools}
            expected = {"prepare_review"}
            if "--haisom-agent" in args:
                expected.add("ask_local_agent")
            if "--allow-client" in args:
                expected.add("ask_client_model")
            assert names == expected
            prepared = await client.call_tool("prepare_review", question)
            assert not prepared.isError and prepared.content[0].text == message and not calls
            if "ask_local_agent" in names:
                local = await client.call_tool("ask_local_agent", question)
                assert not local.isError and local.content[0].text == "local reply" and not calls
            if "ask_client_model" in names:
                result = await client.call_tool("ask_client_model", question)
                if sampling:
                    assert not result.isError and result.content[0].text == "synthetic reply"
                    assert len(calls) == 1 and calls[0].includeContext == "none"
                    assert calls[0].messages[0].content.text == message
                else:
                    assert result.isError and not calls


async def main():
    await verify()
    await verify("--allow-client")
    with tempfile.TemporaryDirectory() as root:
        worker = Path(root) / "haisom_connector.py"
        worker.write_text("""print('{"ok":true,"result":"local reply"}')\n""")
        await verify("--allow-client", "--haisom-agent", str(worker), "--workspace", root, sampling=True)
    print("Verified MCP prompt retrieval, local delegation and optional client sampling.")


if __name__ == "__main__":
    asyncio.run(asyncio.wait_for(main(), timeout=90))
