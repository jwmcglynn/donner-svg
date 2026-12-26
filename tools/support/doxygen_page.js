DoxygenAwesomeFragmentCopyButton.init();
DoxygenAwesomeDarkModeToggle.init();
DoxygenAwesomeParagraphLink.init();
DoxygenAwesomeInteractiveToc.init();
DoxygenAwesomeTabs.init();

function unescapeHtml(str) {
  return str
    .replace(/&gt;/g, ">")
    .replace(/&lt;/g, "<")
    .replace(/&amp;/g, "&");
}

if (window.mermaid) {
  window.mermaid.startOnLoad = false;
}

$(document).ready(function () {
  const elementCode = ".mermaid";

  $(elementCode).each(function () {
    const decodedHtml = unescapeHtml($(this).html());
    $(this).attr("data-original-code", decodedHtml);
  });

  const loadMermaid = function (theme) {
    if (!window.mermaid) {
      return Promise.resolve();
    }
    window.mermaid.initialize({ theme });
    return window.mermaid.init({ theme }, document.querySelectorAll(elementCode));
  };

  const resetProcessed = function () {
    $(elementCode).each(function () {
      $(this).removeAttr("data-processed");
      $(this).html($(this).attr("data-original-code") || "");
    });
  };

  const observer = new MutationObserver(() => {
    if (document.documentElement.classList.contains("dark-mode")) {
      resetProcessed();
      loadMermaid("dark").catch(console.error);
    } else if (document.documentElement.classList.contains("light-mode")) {
      resetProcessed();
      loadMermaid("default").catch(console.error);
    }
  });
  observer.observe(document.documentElement, {
    attributes: true,
    attributeFilter: ["class"],
  });
});
