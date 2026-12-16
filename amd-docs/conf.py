# Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Configuration file for the Sphinx documentation builder.

import re
import sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parent.parent))

html_theme = "rocm_docs_theme"
html_theme_options = {
    "flavor": "rocm-ls",
    "repository_url": "https://github.com/AMD-Ecosystem/minimap2",
    "path_to_docs": "amd-docs",
    "repository_branch": "docs/26.11",
    "use_repository_button": True,
    "use_issues_button": True,
    "use_download_button": True,
}

html_context = {
    "docs_header_version": "26.11"
}

setting_all_article_info = True
all_article_info_os = ["linux"]
all_article_info_author = ""

version_number = "2.31.0"

project = "minimap2 2.31.0 on ROCm"
author = "Advanced Micro Devices, Inc."
copyright = "Copyright (c) 2026 Advanced Micro Devices, Inc. All rights reserved."
version = version_number
release = version_number

external_toc_path = "./sphinx/_toc.yml"

extensions = [
    "rocm_docs",
    "breathe",
    "sphinx.ext.intersphinx",
    "sphinx.ext.autodoc",
    "sphinx.ext.autosummary",
    "sphinx.ext.doctest",
    "sphinx_copybutton",
]

autodoc_default_options = {
    "members": True,
    "undoc-members": True,
    "special-members": "__init__, __getitem__",
    "inherited-members": True,
    "show-inheritance": True,
    "imported-members": False,
    "member-order": "bysource",
}

html_title = f"{project} documentation"

external_projects_current_project = "minimap2 on ROCm"
external_projects_remote_repository="" 
