SHELL := /bin/sh
.DEFAULT_GOAL := help

ROOT_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
WORKFLOW_DIR ?= $(ROOT_DIR)/scripts/workflow
BUILD_DIR ?= $(ROOT_DIR)/.build
PREFIX ?= $(HOME)/.local
BINDIR ?= $(PREFIX)/bin
LIBEXECDIR ?= $(PREFIX)/libexec/mytube
DATADIR ?= $(PREFIX)/share/mytube
JOBS ?=
INSTALL_SYSTEM_DEPS ?=

export BUILD_DIR PREFIX BINDIR LIBEXECDIR DATADIR JOBS INSTALL_SYSTEM_DEPS

.PHONY: help bootstrap build test install clean

help:
	@printf '%s\n' 'MyTube developer workflow' '' 'Targets:' \
	  '  make bootstrap' '  make build' '  make test' '  make install' '  make clean' '' \
	  'Variables:' '  BUILD_DIR PREFIX BINDIR LIBEXECDIR DATADIR JOBS INSTALL_SYSTEM_DEPS'

bootstrap:
	@"$(WORKFLOW_DIR)/bootstrap.sh"

build:
	@"$(WORKFLOW_DIR)/build.sh"

test:
	@"$(WORKFLOW_DIR)/test.sh"

install: build
	@"$(WORKFLOW_DIR)/install.sh"

clean:
	@"$(WORKFLOW_DIR)/clean.sh"
