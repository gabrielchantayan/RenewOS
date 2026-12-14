import React from "react";

const useHeadingFocus = () => {
  const headingRef = React.useRef<HTMLHeadingElement>(null);
  React.useEffect(() => {
    headingRef.current?.focus({ preventScroll: true });
  }, []);
  return { headingRef };
};

export { useHeadingFocus };
