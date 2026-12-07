PYTHON       ?= python3
CORE         ?= 8
EXP2_CORE    ?=
EXTRA_ARGS   ?=
EXTRA_CFLAGS ?=

EXP2_FLAG    := $(if $(EXP2_CORE),--exp2-core $(EXP2_CORE),)
EXP2_EFF_CORE := $(or $(EXP2_CORE),$(CORE))

SUBDIRS := \
	01_prefetcher_trigger \
	02_cache_smt_isolation \
	03_pa_indexing_hash \
	04_table_org_replacement \
	05_primitives_and_mitigation \
	06_tlb_and_transient_char \
	07_control_flow_and_trace_bench \
	08_primitive_pocs

.PHONY: all clean distclean help run run-sudo run-nosudo \
        run-01 run-02 run-03 run-03-sudo run-04 run-05 run-06 run-07 run-08 \
        $(SUBDIRS)

all:
	@for d in $(SUBDIRS); do $(MAKE) -C $$d all EXTRA_CFLAGS="$(EXTRA_CFLAGS)" || exit 1; done

run: all
	$(PYTHON) run_all.py -c $(CORE) $(EXP2_FLAG) $(EXTRA_ARGS)

run-sudo: all
	sudo -E $(PYTHON) run_all.py -c $(CORE) $(EXP2_FLAG) $(EXTRA_ARGS)

run-nosudo: all
	$(PYTHON) run_all.py -c $(CORE) $(EXP2_FLAG) --no-sudo $(EXTRA_ARGS)

run-01:
	$(MAKE) -C 01_prefetcher_trigger run PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-02:
	$(MAKE) -C 02_cache_smt_isolation run PYTHON="$(PYTHON)" CORE="$(EXP2_EFF_CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-03:
	$(MAKE) -C 03_pa_indexing_hash run PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-03-sudo:
	$(MAKE) -C 03_pa_indexing_hash run-sudo PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-04:
	$(MAKE) -C 04_table_org_replacement run PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-05:
	$(MAKE) -C 05_primitives_and_mitigation run PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-06:
	$(MAKE) -C 06_tlb_and_transient_char run PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-07:
	$(MAKE) -C 07_control_flow_and_trace_bench run PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

run-08:
	$(MAKE) -C 08_primitive_pocs run PYTHON="$(PYTHON)" CORE="$(CORE)" EXTRA_ARGS="$(EXTRA_ARGS)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)"

clean:
	@for d in $(SUBDIRS); do $(MAKE) -C $$d clean; done

distclean:
	@for d in $(SUBDIRS); do $(MAKE) -C $$d distclean; done
	rm -rf results

help:
	@echo "ZenFetch (HPCA 2027) Artifact Evaluation Makefile"
	@echo ""
	@echo "Build & Clean:"
	@echo "  make all                         Build all 8 C microbenchmark modules into each module's build/"
	@echo "  make clean                       Remove compiled binaries in each module's build/"
	@echo "  make distclean                   Remove compiled binaries and transient results/"
	@echo ""
	@echo "Run Full Suite:"
	@echo "  make run [CORE=8] [PYTHON=...]   Run all 8 experiments (auto-uses passwordless sudo for Exp 3)"
	@echo "  make run-sudo [CORE=8]           Run all 8 experiments under sudo (full Exp 3 pagemap/hugepage)"
	@echo "  make run-nosudo [CORE=8]         Run all 8 experiments strictly unprivileged (--no-sudo)"
	@echo ""
	@echo "Run Individual Experiments:"
	@echo "  make run-01 [CORE=8]             Exp 1: Trigger Threshold (TR=4) & Multi-Line Sweep"
	@echo "  make run-02 [CORE=8]             Exp 2: Cache Residency & SMT Isolation (EXP2_CORE overrides)"
	@echo "  make run-03 / run-03-sudo        Exp 3: VA-vs.-PA & 12-bit XOR IPA Hash Recovery"
	@echo "  make run-04 [CORE=8]             Exp 4: 32x3-Way LRU Table, C1 & C2 Checks"
	@echo "  make run-05 [CORE=8]             Exp 5: PageSweep, Cross-Process Invalidate+Probe & Sanitizer"
	@echo "  make run-06 [CORE=8]             Exp 6: DTLB Walk, Page Permissions, TLB Check Bypass & Speculative Trigger"
	@echo "  make run-07 [CORE=8]             Exp 7: Proof-of-Concept Rejection-Loop & 6-Class Trace Benchmark"
	@echo "  make run-08 [CORE=8]             Exp 8: Compiled .text if/else Branch Probe & cmov Mitigation"
	@echo ""
	@echo "Variables: CORE=$(CORE)  EXP2_CORE=$(EXP2_CORE)  PYTHON=$(PYTHON)  EXTRA_ARGS=$(EXTRA_ARGS)  EXTRA_CFLAGS=$(EXTRA_CFLAGS)"
