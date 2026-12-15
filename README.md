# spear_cqlib (beta)

**Website:** [spear-uic.github.io/CQLab](https://spear-uic.github.io/CQLab/): what it does, the library reference,
the [manual](https://spear-uic.github.io/CQLab/files/cqlab_beta_manual.pdf) and an FAQ.
**Install:** `pip install spear_cqlib` ([PyPI](https://pypi.org/project/spear-cqlib/)). **Releases:** the tags of
this repository, one for each version published on PyPI.

Experiments with job schedulers on a simulated supercomputer. Choose a machine, what happens on it, and a few
scheduling rules; CQLab plays them all on the same jobs, many times, says who is better and how sure that is, and
lets you watch any match as it was played: the machine room, the network, the queue, every job.

This is a first beta: four invented machines and five rules by name. Interfaces may still change.

## Install

```bash
pip install spear_cqlib
```

Python 3.9 or later, on macOS or Linux, and a C++ compiler: the simulator comes as source and is compiled the first
time it is used, which takes a few seconds to a minute.

## Start

```bash
cqlab web
```

opens the page on this computer (http://127.0.0.1:8200). Choose a machine and scenarios, pick the rules, and run the
experiment. Results stay in `~/.cqlab`.

## In Python

```python
import cqlib

r = cqlib.compare(["fcfs", "sjf", "least_area"], "burst", trials=12)
print(r)                      # who is better, with 95% intervals
r.plot().save("r.svg")        # or r.plot() in a notebook
r.dashboard()                 # the same result on the page
```

`cqlib.record` plays one match and keeps everything that happened, `cqlib.why` says where a difference comes from,
`cqlib.holds` whether it would stand if our assumptions were wrong, and `cqlib.upgrade` what a better machine is worth.

## On the command line

```bash
cqlab compare fcfs sjf least_area --on burst --seeds 12
cqlab scenarios
cqlab schedulers
```

## What is in this beta

- **Machines:** `mini` (256 nodes), `medium` (1,024), `large` (4,096) and `giant` (16,384). They are invented, not
  models of real machines. The larger three come with five network layouts: dragonfly, fat tree, fat tree 2:1, 3D
  torus and hypercube, as in `medium-torus/baseline`.
- **Rules by name:** `fcfs`, `sjf`, `least_area`, `fair_share` and `random`. Any formula of what is known of a job and
  the machine is a rule too, such as `"walltime * procs"`, and `@` chooses the nodes: `"sjf @ group_aware"`.
- **Scenarios:** an ordinary day and fourteen others, such as bursts of work, a crowded network, slow nodes, a heat
  wave or a power cap: `cqlab scenarios`.
- **Measures:** slowdown, waiting, time to result, the longest waits, how evenly users are treated, energy, and the
  node-hours lost to crowded links, slow nodes and heat.

## The jobs

They are synthetic: drawn from statistics of public workload traces and from measurements that others published of
real machines in daily use. No job in them ever ran anywhere.

## License

MIT. Made by the UIC SPEAR group.
