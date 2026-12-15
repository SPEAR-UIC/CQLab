"""Agents to try, and to start your own from: each looks at a state and answers with a selection.

They are ordinary functions. Copy one into a file, name it decide, change it, and play it with
`lab agent my_agent.py --every 30min`.
"""


def switch(state):
    """Changes the rule with the load: small jobs first while more is asked for than the machine has."""
    machine = state["machine"]
    if machine["longest"] > 24 * 3600:
        return {"rule": "fcfs", "reason": "somebody has waited for a day"}
    if machine["demand"] > machine["total"]:
        return {"rule": "least_area", "reason": f"{machine['queue']} jobs ask for {machine['demand'] / machine['total']:.1f} machines"}
    return {"rule": "aging", "reason": "there is room"}


def pick(state):
    """Chooses the jobs itself: what fits on the free nodes now, the least work first."""
    free, chosen = state["machine"]["free"], []
    for job in sorted(state["queue"], key=lambda job: job["procs"] * job["walltime"]):
        if job["procs"] <= free:
            chosen.append(job["id"])
            free -= job["procs"]
    return {"jobs": chosen, "rule": "least_area", "reason": f"{len(chosen)} jobs fit now"}


PREFIX = "example/"
ALL = {f.__name__: f for f in (switch, pick)}


def names() -> list[str]:
    return [PREFIX + k for k in ALL]


def get(name: str):
    f = ALL.get(name[len(PREFIX):])
    if f is None:
        raise ValueError(f"there is no example '{name}'; there are: {', '.join(names())}")
    return f
