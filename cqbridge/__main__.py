"""An agent in a file, put where CQLab can reach it: python3 -m cqbridge my_agent.py [--join [ADDRESS] | --serve PORT]

Or CQLab's matches for an app that uses tools, over MCP: python3 -m cqbridge --mcp [ADDRESS]"""

import argparse
import sys

from . import AgentError, Page, join, lines, maker, serve


def main() -> int:
    ap = argparse.ArgumentParser(prog="python3 -m cqbridge", description="Connects an agent to CQLab. Without an option it is a program: a state a line comes in, an answer a line goes out.")
    ap.add_argument("agent", nargs="?", help="a .py file with decide(state), or a class decide with a method decide")
    how = ap.add_mutually_exclusive_group()
    how.add_argument("--join", nargs="?", const="", metavar="ADDRESS", help="play for CQLab's web page (default: the one on this computer)")
    how.add_argument("--serve", type=int, metavar="PORT", help="be an address: http://127.0.0.1:PORT")
    how.add_argument("--mcp", nargs="?", const="", metavar="ADDRESS", help="be an MCP server on input and output, for an app such as Claude that then plays for CQLab's web page")
    args = ap.parse_args()
    if args.mcp is None and not args.agent:
        ap.error("say which agent: a .py file with decide(state)")

    def heard(state, said, problem):
        print(f"{state.get('call', 'end'):>5}  {state.get('clock', '')}  {problem or said or 'as before'}", file=sys.stderr, flush=True)
    try:
        if args.mcp is not None:
            from .mcp import serve_stdio
            serve_stdio(Page(args.mcp or None))
            return 0
        maker(args.agent)                              # say what is wrong with it now, not at the first question
        if args.join is not None:
            join(args.agent, args.join or None, heard)
        elif args.serve:
            serve(args.agent, args.serve, heard, ready=lambda s: print(f"Your agent is at http://127.0.0.1:{s.server_address[1]}", file=sys.stderr, flush=True))
        else:
            lines(args.agent)
    except (ValueError, OSError, AgentError) as exc:
        print(f"cqbridge: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
